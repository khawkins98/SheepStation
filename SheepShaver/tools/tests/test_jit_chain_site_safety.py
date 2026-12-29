#!/usr/bin/env python3
"""Structural guards for invalidation-safe AArch64 JIT block chaining.

The native behavioral lane lives in ``make test-jit-chain-invalidation``.  These
checks complement it by pinning ordering and fail-closed properties that are
otherwise impractical to drive through a 65,536-entry metadata pool.
"""

from pathlib import Path
import unittest

from source_audit import SourceAuditCase, read_source


SOURCE = (
    Path(__file__).resolve().parents[2]
    / "src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp"
)
HEADER = SOURCE.with_name("ppc-jit.h")
CENSUS = Path(__file__).resolve().parents[1] / "diagnostics" / "ss-rage128ps-game-census.py"


# ANCHOR NOTE (#1307/#1316): the per-word loop bound was renamed
# PPC_JIT_AARCH64_MAX_BLOCK_INSNS -> compile_insn_limit. The macro still exists
# and the assertions below that name it remain correct; only the two LOOP
# anchors rotted, so this file died with a bare "could not find code under
# test" and had been RED on main since 4919cd5ba. An unread red, not a caught
# regression -- and unread specifically because this module sits in the
# Makefile's test-sheep target but in NO workflow, so no CI job has run it.
class JitChainSiteSafetyCase(SourceAuditCase):
    @classmethod
    def setUpClass(cls):
        cls.source = read_source(SOURCE)
        cls.header = read_source(HEADER)
        cls.internal = read_source(SOURCE.with_name("ppc-jit-internal.h"))
        cls.alu = read_source(SOURCE.with_name("ppc-jit-alu.cpp"))
        cls.canonical = read_source(SOURCE.with_name("ppc-jit-canonical.cpp"))
        cls.census = read_source(CENSUS)

    def test_exact_chain_break_preserves_jit_and_covers_both_patch_paths(self):
        self.assertIn('getenv("NS_JIT_CHAIN_BREAK_PC")', self.source)
        self.assertIn("value & 3u", self.source)
        self.assertIn("jit_chain_break_init();", self.source)

        patch_start = self.source.index("void patch_chain_sites(")
        patch_end = self.source.index("void jit_bc_invalidate_pc(", patch_start)
        patch = self.source[patch_start:patch_end]
        target_guard = patch.index("jit_chain_break_target(pc)")
        live_write = patch.index("*site->patch_loc =", target_guard)
        self.assertLess(target_guard, live_write)
        self.assertIn("jit_chain_break_insertions++;", patch)

        epilogue_start = self.source.index("void emit_epilogue_with_pc(")
        epilogue_end = self.source.index(
            "/* Inline interpreter-call bridge", epilogue_start)
        epilogue = self.source[epilogue_start:epilogue_end]
        guard = epilogue.index("jit_chain_break_target(next_pc)")
        lookup = epilogue.index("jit_bc_lookup(next_pc)")
        record = epilogue.index("record_chain_site(next_pc, patch_loc)")
        self.assertLess(guard, lookup)
        self.assertLess(guard, record)
        self.assertIn("jit_chain_break_epilogues++;", epilogue)
        self.assertIn(
            "[JIT-CHAIN-BREAK] target=%08x epilogues=%llu insertions=%llu single_blocks=%llu",
            self.source,
        )

        compile_start = self.source.index("bool ppc_jit_aarch64_compile(")
        compile_body = self.source[compile_start:]
        loop = compile_body.index(
            "for (int i = 0; i < compile_insn_limit; i++)"
        )
        split = compile_body.index(
            "n_compiled > 0 && jit_chain_break_target(cur_pc)", loop
        )
        fetch = compile_body.index("jit_fetch_ptr(cur_pc, ram, ramsize)", loop)
        compile_one = compile_body.index("compile_one(jit, op, cur_pc", loop)
        self.assertLess(split, fetch)
        self.assertLess(split, compile_one)
        self.assertIn("emit_epilogue_with_pc(jit, cur_pc);", compile_body[split:fetch])
        # The n_compiled guard is the self-target escape: a block dispatched at
        # the protected PC still reaches native codegen and the arena store log.
        self.assertIn("n_compiled > 0", compile_body[split - 32:split + 80])
        post_compile = compile_body.index("jit_total_hit++;", compile_one)
        single = compile_body.index(
            "jit_chain_break_target(pc) && n_compiled == 1", post_compile
        )
        exits = compile_body.index("if (compile_one_exits)", post_compile)
        self.assertLess(single, exits)
        self.assertIn("jit_chain_break_single_blocks++;", compile_body[single:exits])
        self.assertIn("emit_epilogue_with_pc(jit, cur_pc);", compile_body[single:exits])

        self.assertIn('"NS_JIT_CHAIN_BREAK_PC",', self.census)
        self.assertIn('"NS_M18_TRACEDB",', self.census)
        self.assertIn('"NS_M18_TRACEDB_JIT",', self.census)
        self.assertIn(
            'extra_env.setdefault("NS_JIT_CHAIN_BREAK_PC", "0x103e6638")',
            self.census,
        )

    def test_chain_site_pool_overflow_fails_closed(self):
        record_start = self.source.index("struct jit_chain_site *record_chain_site(")
        patch_start = self.source.index("void patch_chain_sites(", record_start)
        record = self.source[record_start:patch_start]
        self.assertIn("chain_site_pool_next >= chain_site_pool_limit", record)
        self.assertIn("return NULL;", record)
        self.assertIn("return &chain_site_pool[idx];", record)
        self.assertIn("chain_sites_dropped++;", record)
        self.assertIn("[JIT-CHAIN] SATURATED", record)

    def test_chain_site_pool_capacity_and_default(self):
        self.assertIn("#define JIT_CHAIN_SITE_POOL 1048576", self.internal)
        self.assertIn("#define JIT_CHAIN_SITE_POOL_DEFAULT 1048576", self.source)
        self.assertIn('getenv("NS_JIT_CHAIN_POOL")', self.source)
        self.assertIn("chain_site_saturation_logged = false;", self.source)
        self.assertIn("chain_pool_near_full", self.source)

    def test_cumulative_chain_telemetry_is_atexit_visible(self):
        self.assertIn("static void jit_chain_stats_dump(void)", self.source)
        init_start = self.source.index("bool ppc_jit_aarch64_init(")
        profile_start = self.source.index("static void jit_profile_dump(", init_start)
        init = self.source[init_start:profile_start]
        self.assertIn("atexit(jit_chain_stats_dump);", init)
        for field in (
            "recorded=%llu", "high_water=%d/%d", "dropped=%llu",
            "patched=%llu", "reverted=%llu", "reach_misses=%llu",
        ):
            self.assertIn(field, self.source)

    def test_new_site_starts_unpatched(self):
        record_start = self.source.index("struct jit_chain_site *record_chain_site(")
        patch_start = self.source.index("void patch_chain_sites(", record_start)
        record = self.source[record_start:patch_start]
        self.assertIn("chain_site_pool[idx].patched   = false;", record)

    def test_compile_time_and_runtime_sites_share_reversible_epilogue(self):
        epilogue_start = self.source.index("void emit_epilogue_with_pc(")
        epilogue_end = self.source.index(
            "/* Inline interpreter-call bridge", epilogue_start)
        epilogue = self.source[epilogue_start:epilogue_end]
        self.assertIn("uint32_t *patch_loc = jit.emit.code_ptr;", epilogue)
        self.assertSourceCount(epilogue, "record_chain_site(next_pc, patch_loc)", 2)
        self.assertIn("bool registration_attempted = false;", epilogue)
        self.assertIn("!emit_direct_chain && !registration_attempted", epilogue)
        self.assertIn("struct jit_chain_site *site =", epilogue)
        self.assertIn("record_chain_site(next_pc, patch_loc);", epilogue)
        self.assertNotIn("chain_site_pool[chain_site_pool_next - 1]", epilogue)
        self.assertIn("site->patched = true;", epilogue)
        self.assertIn("emit32(jit, direct_chain_word);", epilogue)
        self.assertIn("a64_ldp_post(jit.emit, 27, 28, A64_SP, 16);", epilogue)
        self.assertIn("a64_ldp_post(jit.emit, 25, 26, A64_SP, 16);", epilogue)
        self.assertIn("a64_ldp_post(jit.emit, A64_FP, A64_LR, A64_SP, 16);", epilogue)
        self.assertIn("a64_ret(jit.emit);", epilogue)
        self.assertSourceCount(epilogue, "return;", 1)
        # The retained-tail target guard is after the one caller charge. It
        # joins the shared ABI restore, whereas the earlier owner/policy guard
        # uses bare_epilogue before that charge. Neither registers an edge.
        tail = epilogue[epilogue.index("else if (jit_retry_tail_target(next_pc))"):
                        epilogue.index("else if (jit_retry_sc_incoming_target(next_pc))")]
        self.assertIn("a64_ldp_post(jit.emit, 27, 28, A64_SP, 16);", tail)
        self.assertNotIn("emit_bare_epilogue(jit);", tail)
        self.assertNotIn("record_chain_site(", tail)
        self.assertNotIn("return;", tail)
        sc = epilogue[epilogue.index("else if (jit_retry_sc_incoming_target(next_pc))"):
                      epilogue.index("else if (!jit_chain_runtime_disabled())")]
        self.assertSourceCount(sc, "a64_ldp_post(jit.emit, 27, 28, A64_SP, 16);", 1)
        self.assertNotIn("emit_bare_epilogue(jit);", sc)
        self.assertNotIn("record_chain_site(", sc)
        self.assertNotIn("return;", sc)
        no_chain = epilogue.index("if (!jit_compile_chaining_allowed())")
        bare = epilogue.index("emit_bare_epilogue(jit);", no_chain)
        early_return = epilogue.index("return;", bare)
        chain_guard = epilogue.index("#if JIT_BLOCK_CHAINING", early_return)
        self.assertLess(no_chain, bare)
        self.assertLess(bare, early_return)
        self.assertLess(early_return, chain_guard)

    def test_block_pool_is_preflighted_before_emission(self):
        insert_start = self.source.index("bool jit_bc_insert(")
        offsets_start = self.source.index("/* ---- Register offsets", insert_start)
        insert = self.source[insert_start:offsets_start]
        self.assertNotIn("jit_bc_flush();", insert)
        self.assertIn("return false;", insert)

        compile_start = self.source.index("bool ppc_jit_aarch64_compile(")
        compile_body = self.source[compile_start:]
        preflight = compile_body.index("jit_bc_pool_next >= jit_bc_pool_limit")
        code_start = compile_body.index("uint32_t *code_start = jit_cache_wp;")
        begin_write = compile_body.index("jit_cache_begin_write();", code_start)
        self.assertLess(preflight, code_start)
        self.assertLess(preflight, begin_write)
        self.assertIn("!jit_bc_insert(", compile_body)
        self.assertIn("out->code = NULL;", compile_body)
        self.assertIn("ppc_jit_aarch64_test_set_block_pool_limit", self.source)
        self.assertIn("ppc_jit_aarch64_test_fail_next_insert", self.source)

    def test_block_pool_has_same_binary_legacy_cap_selector(self):
        self.assertIn("#define JIT_BC_POOL     524288", self.internal)
        self.assertIn("#define JIT_BC_POOL_DEFAULT 131072", self.source)
        self.assertIn('getenv("NS_JIT_BLOCK_POOL")', self.source)
        self.assertIn("#define JIT_BC_POOL_REUSE_DEFAULT JIT_BC_POOL", self.source)
        # #2601: the pool default follows the EFFECTIVE reuse mode, so it must be
        # resolved after jit_content_reuse_init() and before the first jit_bc_flush.
        init = self.source.index("bool ppc_jit_aarch64_init(size_t cache_size_kb)")
        reuse = self.source.index("jit_content_reuse_init();", init)
        pool = self.source.index("jit_block_pool_configure(strcmp(jit_cr_effective, \"0\") != 0)", init)
        flush = self.source.index("jit_bc_flush();", init)
        self.assertLess(reuse, pool)
        self.assertLess(pool, flush)

    def test_midpoint_stub_island_skip_precedes_code_start(self):
        for fn, text in (("bool ppc_jit_aarch64_compile(", self.source),
                         ("ppc_jit_aarch64_compile_canonical(", self.canonical)):
            start = text.index(fn)
            body = text[start:]
            skip = body.index("jit_cache_skip_stub_island(")
            code_start = body.index("uint32_t *code_start = jit_cache_wp;")
            self.assertLess(skip, code_start, fn)

    def test_far_link_slot_is_visible_before_any_site_names_it(self):
        start = self.source.index("bool jit_chain_link_offset(")
        body = self.source[start:self.source.index("\n}\n", start)]
        write = body.index("*slot = jit_encode_b_imm26(slot_off);")
        invalidate = body.index("jit_cache_end_write(slot, sizeof(uint32_t));", write)
        publish = body.index("chain_veneer_hash[h] =", invalidate)
        self.assertLess(publish, body.index("return true;", publish))
        # One write in the helper: an existing slot is never retargeted.
        self.assertSourceCount(body, "\t*slot = ", 1)

    def test_every_link_path_uses_the_far_link_helper(self):
        branches = read_source(SOURCE.with_name("ppc-jit-branches.cpp"))
        self.assertSourceCount(self.source, "jit_chain_link_offset(", 4)
        self.assertSourceCount(branches, "jit_chain_link_offset(", 2)
        self.assertNotIn("jit_b_imm26_reachable(", branches)

    def test_incomplete_blocks_are_never_published_as_chain_targets(self):
        insert_start = self.source.index("bool jit_bc_insert(")
        offsets_start = self.source.index("/* ---- Register offsets", insert_start)
        insert = self.source[insert_start:offsets_start]
        self.assertSourceCount(insert, "complete ? chain_code : NULL", 2)
        self.assertSourceCount(insert, "if (complete)", 2)

        epilogue_start = self.source.index("void emit_epilogue_with_pc(")
        epilogue_end = self.source.index(
            "void emit_unchained_epilogue_with_pc(", epilogue_start)
        epilogue = self.source[epilogue_start:epilogue_end]
        self.assertIn(
            "chain_target && chain_target->complete && chain_target->chain_code",
            epilogue,
        )

        compile_start = self.source.index("bool ppc_jit_aarch64_compile(")
        compile_body = self.source[compile_start:]
        self.assertIn("bool emitted_exit = false;", compile_body)
        self.assertIn("bool compile_one_exits = false;", compile_body)
        self.assertIn("compile_one(jit, op, cur_pc, &compile_one_exits, sl_plan.active && sl_plan.segmented)", compile_body)
        self.assertIn("if (!emitted_exit)", compile_body)
        self.assertNotIn("bool ends_with_ret", compile_body)

    def test_range_invalidation_is_called_once_per_cpu_invalidation(self):
        cpu_source_path = (
            Path(__file__).resolve().parents[2]
            / "src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp"
        )
        cpu_source = read_source(cpu_source_path)
        start = cpu_source.index("void powerpc_cpu::invalidate_cache_range(")
        body = cpu_source[start:]
        self.assertSourceCount(body, "ppc_jit_aarch64_invalidate_range_profiled(", 1)

    def test_range_invalidation_uses_full_source_span_and_flushes_icache(self):

        invalidate_start = self.source.index("void ppc_jit_aarch64_invalidate_pc(")
        has_block_start = self.source.index("bool ppc_jit_aarch64_has_block(", invalidate_start)
        invalidate_pc = self.source[invalidate_start:has_block_start]
        self.assertIn("ppc_jit_aarch64_invalidate_range(pc, pc + 1u);", invalidate_pc)

        range_start = self.source.index("void ppc_jit_aarch64_invalidate_range(")
        compile_start = self.source.index("bool ppc_jit_aarch64_compile(", range_start)
        invalidate_range = self.source[range_start:compile_start]
        self.assertIn("auto block_overlaps =", invalidate_range)
        self.assertIn("e->n_insns", invalidate_range)
        self.assertIn("jit_bc_find_entry(s->target_pc)", invalidate_range)
        self.assertIn("target_is_victim", invalidate_range)
        restore = invalidate_range.index("*s->patch_loc = JIT_EPILOGUE_FIRST_LDP")
        clear = invalidate_range.index("s->patched = false", restore)
        flush = invalidate_range.index("jit_cache_flush(fw_addr, fw_len)", clear)
        end_write = invalidate_range.index("jit_cache_end_write(fw_addr, fw_len)", flush)
        victim_start = invalidate_range.index("auto invalidate_victim =", clear)
        nullify = invalidate_range.index("e->code = NULL", victim_start)
        self.assertLess(restore, clear)
        self.assertLess(clear, flush)
        self.assertLess(flush, end_write)
        self.assertLess(clear, nullify)
        self.assertIn("if (block_overlaps(&jit_bc_pool[i]))", invalidate_range)
        self.assertIn("visit_victims();", invalidate_range)

    def test_indexed_invalidation_is_explicit_and_uses_registered_target_buckets(self):
        range_start = self.source.index("void ppc_jit_aarch64_invalidate_range_profiled(")
        compile_start = self.source.index("bool ppc_jit_aarch64_compile(", range_start)
        invalidate_range = self.source[range_start:compile_start]
        self.assertIn('getenv("NS_JIT_INVALIDATION_INDEXED")', self.source)
        self.assertIn("chain_site_heads[(target_pc >> 2) & JIT_BC_MASK]", invalidate_range)
        self.assertIn("if (block_overlaps(&jit_bc_pool[i]))", invalidate_range)
        self.assertIn("revert_exact_target(e->pc)", invalidate_range)
        self.assertIn("Exhaustive chain lookup needs live block metadata", invalidate_range)

    def test_indexed_mode2_is_the_default_and_zero_opts_out(self):
        """#1854: unset/empty selects mode 2; only an explicit "0" restores
        the exhaustive walk, and every selection names its source."""
        start = self.source.index("static int jit_invalidation_mode(void)")
        body = self.source[start:self.source.index("static const char *jit_invalidation_mode_source", start)]
        unset = body.index("if (!e || !*e)")
        self.assertIn("mode = 2;", body[unset:body.index("else if", unset)])
        zero = body.index('strcmp(e, "0") == 0')
        self.assertIn("mode = 0;", body[zero:body.index("else if", zero)])
        self.assertIn("source=%s", self.source)
        self.assertIn("exhaustive walk selected mode=0 source=env", self.source)

    def test_block_victim_index_is_bounded_by_maximum_block_span(self):
        range_start = self.source.index("void ppc_jit_aarch64_invalidate_range_profiled(")
        compile_start = self.source.index("bool ppc_jit_aarch64_compile(", range_start)
        invalidate_range = self.source[range_start:compile_start]
        self.assertIn('getenv("NS_JIT_INVALIDATION_BLOCK_INDEXED")', self.source)
        self.assertIn("jit_invalidation_mode() == 2", self.source)
        self.assertIn(
            "PPC_JIT_AARCH64_MAX_BLOCK_INSNS = 512", self.header
        )
        self.assertIn(
            "(uint64_t)PPC_JIT_AARCH64_MAX_BLOCK_INSNS * 4u",
            invalidate_range,
        )
        self.assertIn("jit_bc_heads[(pc >> 2) & JIT_BC_MASK]", invalidate_range)
        self.assertIn("e->pc == pc", invalidate_range)
        self.assertIn("candidate_words < (uint64_t)jit_bc_pool_next", invalidate_range)
        self.assertIn("if (block_overlaps(e))", invalidate_range)
        compile_body = self.source[compile_start:]
        self.assertIn(
            "insn_code_offset[PPC_JIT_AARCH64_MAX_BLOCK_INSNS]", self.source
        )
        self.assertIn(
            "insn_ppc_pc[PPC_JIT_AARCH64_MAX_BLOCK_INSNS]", self.source
        )
        self.assertIn(
            "for (int i = 0; i < compile_insn_limit; i++)",
            compile_body,
        )
        self.assertIn(
            "insn_count < PPC_JIT_AARCH64_MAX_BLOCK_INSNS", compile_body
        )

    def test_flush_geometry_observer_is_explicit_and_does_not_change_flush(self):
        range_start = self.source.index("void ppc_jit_aarch64_invalidate_range_profiled(")
        compile_start = self.source.index("bool ppc_jit_aarch64_compile(", range_start)
        invalidate_range = self.source[range_start:compile_start]
        self.assertIn('getenv("NS_JIT_INVALIDATION_FLUSH_PROFILE")', self.source)
        self.assertIn("invalidation_patch_page_scratch[JIT_CHAIN_SITE_POOL]", self.source)
        self.assertIn("std::sort(invalidation_patch_page_scratch", invalidate_range)
        self.assertIn("effect->patch_pages * 4096u", invalidate_range)
        self.assertIn("jit_cache_end_write(fw_addr, fw_len)", invalidate_range)

    def test_owner_observer_uses_exact_translation_identity_without_changing_behavior(self):
        record_start = self.source.index("struct jit_chain_site *record_chain_site(")
        patch_start = self.source.index("void patch_chain_sites(", record_start)
        record = self.source[record_start:patch_start]
        self.assertIn('getenv("NS_JIT_CHAIN_OWNER_PROFILE")', self.source)
        self.assertIn("owner_pc", record)
        self.assertIn("owner_code", record)
        self.assertIn("owner->code == site->owner_code", self.source)
        self.assertIn("jit_chain_owner_compile_scope chain_owner_scope(pc, code_start);", self.source)

        range_start = self.source.index("void ppc_jit_aarch64_invalidate_range_profiled(")
        compile_start = self.source.index("bool ppc_jit_aarch64_compile(", range_start)
        invalidate_range = self.source[range_start:compile_start]
        self.assertIn("owner_live_reverted++", invalidate_range)
        self.assertIn("owner_stale_reverted++", invalidate_range)
        self.assertIn("owner_live_at_patch_reverted++", invalidate_range)
        self.assertIn("owner_stale_at_patch_reverted++", invalidate_range)
        self.assertNotIn("continue; /* owner", invalidate_range)
        self.assertIn("*s->patch_loc = JIT_EPILOGUE_FIRST_LDP", invalidate_range)

    def test_stale_owner_treatment_skips_only_runtime_repatch(self):
        patch_start = self.source.index("void patch_chain_sites(")
        invalidate_start = self.source.index(
            "void ppc_jit_aarch64_invalidate_range_profiled(", patch_start
        )
        patch = self.source[patch_start:invalidate_start]
        self.assertIn('getenv("NS_JIT_CHAIN_SKIP_STALE_OWNER")', self.source)
        owner_check = patch.index("!owner_live && jit_chain_skip_stale_owner_enabled()")
        skip = patch.index("continue;", owner_check)
        write = patch.index("*site->patch_loc =", owner_check)
        self.assertLess(owner_check, skip)
        self.assertLess(skip, write)
        self.assertIn("chain_owner_patches_stale_skipped++;", patch)
        self.assertNotIn("site->patched = false", patch[owner_check:skip])

    def test_stale_owner_suppression_defaults_on_with_explicit_legacy_arm(self):
        self.assertIn(
            'enabled = (!e || !*e || strcmp(e, "0") != 0) ? 1 : 0;',
            self.source,
        )
        self.assertIn("opt-out NS_JIT_CHAIN_SKIP_STALE_OWNER=0", self.source)

    def test_stale_owner_recycling_unlinks_then_reuses(self):
        self.assertIn('getenv("NS_JIT_CHAIN_RECYCLE_STALE_OWNER")', self.source)
        patch_start = self.source.index("void patch_chain_sites(")
        invalidate_start = self.source.index(
            "void ppc_jit_aarch64_invalidate_range_profiled(", patch_start
        )
        patch = self.source[patch_start:invalidate_start]
        unpatched = patch.index("!site->patched")
        recycle = patch.index("jit_chain_recycle_stale_owner_enabled()", unpatched)
        unlink = patch.index("chain_site_heads[bucket] = next", recycle)
        inactive = patch.index("site->active = false", unlink)
        free = patch.index("chain_site_free_head = idx", inactive)
        self.assertLess(unpatched, recycle)
        self.assertLess(recycle, unlink)
        self.assertLess(unlink, inactive)
        self.assertLess(inactive, free)

        record_start = self.source.index("struct jit_chain_site *record_chain_site(")
        record_end = self.source.index("static bool jit_chain_site_owner_is_live", record_start)
        record = self.source[record_start:record_end]
        pop = record.index("idx = chain_site_free_head")
        active = record.index("chain_site_pool[idx].active    = true")
        insert = record.index("chain_site_heads[bucket]       = idx")
        self.assertLess(pop, active)
        self.assertLess(active, insert)

    def test_altivec_opcode_bisection_preserves_decode_order(self):
        self.assertIn('"NS_JIT_SKIP_VXO"', self.alu)
        self.assertIn('"NS_JIT_SKIP_VAO"', self.alu)
        vxo_skip = self.alu.index("if (skip_vxo[vxo]) return false")
        vxo_switch = self.alu.index("switch (vxo)", vxo_skip)
        vao_skip = self.alu.index("if (skip_vao[vao]) return false", vxo_switch)
        vao_switch = self.alu.index("switch (vao)", vao_skip)
        self.assertLess(vxo_skip, vxo_switch)
        self.assertLess(vxo_switch, vao_skip)
        self.assertLess(vao_skip, vao_switch)


GLUE = Path(__file__).resolve().parents[2] / "src/kpx_cpu/sheepshaver_glue_tests.cpp"

# #2017 (e): the production selector's answers, including the unrecognised
# values the old glue-fixture atoi() mirror got wrong ("abc" -> 0, "02" -> 2).
MODE_EXPECT = {None: 2, "": 2, "0": 0, "1": 1, "2": 2, "abc": 1, "02": 1, "3": 1}

MODE_DRIVER = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
/* JIT_INVALIDATION_MODE */
int main(void) { printf("%d\n", jit_invalidation_mode()); return 0; }
'''


def invalidation_mode_function(text):
    start = text.index("static int jit_invalidation_mode(void)")
    end = text.index("\n}\n", start) + 3
    return text[start:end]


def run_modes(function_source):
    """{env value: mode} for the extracted selector, one process per value (it latches)."""
    import os
    import shutil
    import subprocess
    import tempfile
    cxx = shutil.which("c++") or shutil.which("clang++") or shutil.which("g++")
    if cxx is None:
        raise unittest.SkipTest("no C++ compiler on PATH")
    got = {}
    with tempfile.TemporaryDirectory() as d:
        src = Path(d) / "mode.cpp"
        exe = Path(d) / "mode"
        src.write_text(MODE_DRIVER.replace("/* JIT_INVALIDATION_MODE */", function_source))
        subprocess.run([cxx, "-std=c++11", "-Wall", str(src), "-o", str(exe)],
                       check=True, capture_output=True, text=True, timeout=120)
        for value in MODE_EXPECT:
            env = dict(os.environ)
            env.pop("NS_JIT_INVALIDATION_INDEXED", None)
            if value is not None:
                env["NS_JIT_INVALIDATION_INDEXED"] = value
            out = subprocess.run([str(exe)], env=env, check=True, capture_output=True, text=True, timeout=30)
            got[value] = int(out.stdout.strip())
    return got


class InvalidationModeSingleParserCase(unittest.TestCase):
    """#2017 (e): one parser for NS_JIT_INVALIDATION_INDEXED.  The glue index-max
    selftest used to re-parse the env with atoi(), which diverges from production on
    unrecognised values, so it could evaluate scan_path_ok for the wrong mode."""

    @classmethod
    def setUpClass(cls):
        cls.source = read_source(SOURCE)
        cls.header = read_source(HEADER)
        cls.glue = read_source(GLUE)

    def test_production_selector_values(self):
        self.assertEqual(run_modes(invalidation_mode_function(self.source)), MODE_EXPECT)

    def test_atoi_mirror_would_be_caught(self):
        # Mutation check: the old fixture's parser, dropped into the selector's shape,
        # must fail the value table above -- this is the divergence #2017 (e) names.
        mirror = ("static int jit_invalidation_mode(void)\n{\n"
                  "\tconst char *e = getenv(\"NS_JIT_INVALIDATION_INDEXED\");\n"
                  "\treturn (e && *e) ? atoi(e) : 2;\n}\n")
        self.assertNotEqual(run_modes(mirror), MODE_EXPECT)

    def test_glue_reads_the_production_selector(self):
        self.assertIn("int ppc_jit_aarch64_invalidation_mode(void);", self.header)
        self.assertIn("int ppc_jit_aarch64_invalidation_mode(void)\n{\n"
                      "\treturn jit_invalidation_mode();\n}", self.source)
        self.assertIn("const int indexed_mode = ppc_jit_aarch64_invalidation_mode();", self.glue)
        # no second parser of this variable anywhere in the glue
        self.assertNotIn('getenv("NS_JIT_INVALIDATION_INDEXED")', self.glue)


class RecyclingPolicyCase(unittest.TestCase):
    """Execute the production policy in fresh processes, including its rollback coupling."""

    @classmethod
    def setUpClass(cls):
        source = read_source(SOURCE)
        cls.policy = "\n".join(
            source[start:source.index("\n}\n", start) + 3]
            for start in [source.index(signature) for signature in (
                "static bool jit_chain_skip_stale_owner_enabled(void)",
                "static bool jit_chain_recycle_stale_owner_enabled(void)",
                "bool ppc_jit_aarch64_chain_recycle_stale_owner_enabled(void)",
            )]
        )

    def evaluate(self, policy):
        import os
        import subprocess
        import tempfile
        values = (None, "", "0", "1", "00", "2", "abc", "false")
        with tempfile.TemporaryDirectory(prefix="chain-recycle-policy-") as tmp:
            src, exe = Path(tmp) / "policy.cpp", Path(tmp) / "policy"
            src.write_text('#include <cstdio>\n#include <cstdlib>\n#include <cstring>\n'
                           + policy + '\nint main() { printf("%d\\n", '
                           'ppc_jit_aarch64_chain_recycle_stale_owner_enabled()); }\n')
            subprocess.run(["c++", "-std=c++11", "-Wall", str(src), "-o", str(exe)],
                           check=True, capture_output=True, timeout=120)
            results = {}
            for skip in values:
                for recycle in values:
                    env = dict(os.environ)
                    for key, value in (("NS_JIT_CHAIN_SKIP_STALE_OWNER", skip),
                                       ("NS_JIT_CHAIN_RECYCLE_STALE_OWNER", recycle)):
                        env.pop(key, None)
                        if value is not None:
                            env[key] = value
                    out = subprocess.run([str(exe)], env=env, check=True,
                                         capture_output=True, text=True, timeout=30)
                    results[skip, recycle] = int(out.stdout.strip())
            return results

    def test_actual_coupled_default_and_rollbacks(self):
        actual = self.evaluate(self.policy)
        self.assertEqual(len(actual), 64)
        for (skip, recycle), enabled in actual.items():
            self.assertEqual(enabled, int(skip != "0" and recycle != "0"),
                             (skip, recycle))

    def test_old_default_and_missing_coupling_are_rejected(self):
        expected = self.evaluate(self.policy)
        start = self.policy.index("static bool jit_chain_recycle_stale_owner_enabled")
        old = self.policy[:start] + self.policy[start:].replace(
            '(!e || !*e || strcmp(e, "0") != 0)',
            '(e && *e && strcmp(e, "0") != 0)', 1)
        self.assertNotEqual(old, self.policy)
        self.assertNotEqual(self.evaluate(old), expected)
        uncoupled = self.policy.replace('jit_chain_skip_stale_owner_enabled() &&', 'true &&')
        self.assertNotEqual(self.evaluate(uncoupled), expected)

    def test_native_fixture_reads_production_policy(self):
        glue = read_source(GLUE)
        self.assertNotIn('getenv("NS_JIT_CHAIN_RECYCLE_STALE_OWNER")', glue)
        self.assertEqual(glue.count(
            'const bool recycle_stale = ppc_jit_aarch64_chain_recycle_stale_owner_enabled();'), 2)

    def test_reuse_witness_does_not_require_owner_profile(self):
        source = read_source(SOURCE)
        start = source.index('void ppc_jit_aarch64_get_chain_owner_stats(')
        body = source[start:source.index('\n}\n', start)]
        guard = body.index('if (!jit_chain_owner_profile_enabled())')
        self.assertLess(body.index('out->sites_stale_recycled ='), guard)
        self.assertLess(body.index('out->sites_reused ='), guard)
        self.assertGreater(body.index('for (int i = 0; i < chain_site_pool_next; i++)'), guard)

    def test_exact_icache_flush_closes_wx_before_invalidation_and_has_overflow_fallback(self):
        source = read_source(SOURCE)
        self.assertIn('getenv("NS_JIT_EXACT_ICACHE_FLUSH")', source)
        self.assertIn("invalidation_patch_loc_scratch[JIT_CHAIN_SITE_POOL]", source)
        # patch_chain_sites must close write window before invalidating batch_locs
        p_start = source.index("void patch_chain_sites(")
        p_end = source.index("void jit_bc_invalidate_pc(", p_start)
        patch_body = source[p_start:p_end]
        p_close = patch_body.index("jit_cache_end_write_only();")
        p_inv = patch_body.index("jit_icache_invalidate_locs(batch_locs, batch_count);", p_close)
        self.assertLess(p_close, p_inv)
        # invalidate_range_profiled must close W^X before exact invalidation and keep overflow fallback
        r_start = source.index("void ppc_jit_aarch64_invalidate_range_profiled(")
        r_end = source.index("extern \"C\" int ppc_jit_aarch64_code_contains(", r_start)
        range_body = source[r_start:r_end]
        self.assertIn("exact_icache && !patch_loc_overflow", range_body)
        r_close = range_body.index("jit_cache_end_write_only();")
        r_inv = range_body.index("jit_icache_invalidate_locs(", r_close)
        self.assertLess(r_close, r_inv)


if __name__ == "__main__":
    unittest.main()
