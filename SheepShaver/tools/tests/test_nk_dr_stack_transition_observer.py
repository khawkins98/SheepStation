#!/usr/bin/env python3
"""Process-isolated behavior tests for the #1092 fail-closed observer."""

import os
from pathlib import Path
import re
import shlex
import subprocess
import tempfile
import unittest


TOOLS = Path(__file__).resolve().parents[1]
ROOT = TOOLS.parent


class StackTransitionObserverTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix="nk-dr-stack-observer-")
        source = Path(cls.tmp.name) / "driver.cpp"
        cls.driver = Path(cls.tmp.name) / "driver"
        source.write_text(r'''
#include "nk_dr_boundary_observer.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool exact_identity = true;
bool RomCompatIsV0227(void) { return exact_identity; }

/* #1148 added a narrow gate-2 mode to ns_dr_stack_transition_instruction whose
 * receiver lives in sheepshaver_glue.cpp -- a translation unit this process-
 * isolated fixture deliberately does not link (it would drag in the whole
 * emulator).  Without this stub the fixture stops LINKING, which unittest
 * reports as a setUpClass error: the observer's 137 behaviour tests then do not
 * run at all and their silence reads as "no observer regressions".
 *
 * It aborts rather than returning: no case here arms gate 2, so a call would
 * mean the fixture had wandered into the narrow mode, and a quiet no-op there
 * would let a gate-2 case "pass" having measured nothing. */
extern "C" void ns_m18_vm_payload_return_stack_transition(int, uint32_t,
        uint32_t, uint32_t, uint32_t, uint32_t)
{
        fputs("UNEXPECTED: fixture reached the #1148 narrow gate-2 receiver\n",
              stderr);
        abort();
}

static void hit(int engine, uint32_t pc, uint32_t op,
                uint32_t a = 0, uint32_t b = 0, uint32_t c = 0)
{
    ns_dr_stack_transition_instruction(engine, pc, op, a, b, c);
}

static void reset_complete(int engine)
{
    const uint32_t pc[] = { 0x6806e9b0u,0x6806e9b4u,0x6806e9b8u,
        0x6806e9bcu,0x6806e9c0u,0x6806e9c4u,0x6806e9c8u,
        0x6806e9ccu,0x6806e9d0u,0x6806e9d4u,0x6806e9d8u,
        0x6806e9dcu,0x6806e9e0u,0x6806e9e4u,0x6806e9e8u };
    const uint32_t op[] = { 0x3b000000u,0x80380000u,0x83180004u,
        0x3b800000u,0x939f0054u,0x3b200027u,0x4d6b5a42u,
        0x3b400000u,0x7c080120u,0x7c0103a6u,0xab780000u,
        0x537d1b78u,0x7fa903a6u,0xaf780002u,0x4e800420u };
    for (unsigned i = 0; i < 15; ++i) {
        uint32_t a = (i == 10 || i == 13) ? 0x5000002au : 0;
        hit(engine, pc[i], op[i], a);
    }
}

static uint32_t bank_selector(uint32_t mode)
{
    static const uint32_t table[] = { 0x48u, 0x48u, 0x4cu, 0x50u };
    return table[mode & 3u];
}

static void generic_switch(int engine, uint32_t old_mode, uint32_t new_sr)
{
    hit(engine, 0x6806c414u, 0x7c862378u, new_sr);
    const uint32_t pc[] = {0x6806c498u,0x6806c49cu,0x6806c4a0u,
        0x6806c4a4u,0x6806c4a8u,0x6806c4acu,0x6806c4b0u,
        0x6806c4b4u,0x6806c4b8u,0x6806c4bcu,0x6806c4c0u,0x6806c4c4u};
    const uint32_t op[] = {0x5327e7beu,0x5099c636u,0x88c70000u,
        0x7f202120u,0x5087a7beu,0x4f4bd182u,0x88e70000u,
        0x4d08c382u,0x7c3f312eu,0x4d08cb82u,0x7c3f382eu,0x4c9a0020u};
    for (unsigned i = 0; i < 12; ++i) {
        uint32_t b = 0, c = 0;
        if (i == 0) b = old_mode;
        if (i == 8) c = bank_selector((old_mode >> 4) & 3u);
        if (i == 10) b = bank_selector((new_sr >> 12) & 3u);
        hit(engine, pc[i], op[i], 0, b, c);
    }
}

static void select_unknown_usp(int engine)
{
    generic_switch(engine, 0x20u, 0);
}

static void context_save(int engine, uint32_t key, uint32_t r1)
{
    /* Exact hook order is the instruction's r3 base, then stored r1 value.
       Keep these deliberately distinct so a key/value swap cannot pass. */
    hit(engine, 0x6806e190u, 0x9023010cu, key, r1);
    hit(engine, 0x6806e194u, 0x98030000u, key);
}

static void context_restore(int engine, uint32_t key, uint32_t result_r1)
{
    hit(engine, 0x6806e1a0u, 0x8023010cu, key);
    hit(engine, 0x6806e1a4u, 0x807f0710u, result_r1, key);
}

static void mixed_context_common_excursion(int engine, uint32_t key,
                                           uint32_t saved_r1)
{
    context_save(engine, key, saved_r1);
    hit(engine, 0x6806e198u, 0x3c800020u);
    hit(engine, 0x6806e19cu, 0x408a0729u);
    hit(engine, 0x6806e8c4u, 0x0fff0001u);
    context_restore(engine, key, saved_r1);
    hit(engine, 0x6806e1f0u, 0x40960018u);
}

static void mixed_context_terminal(int engine, uint32_t r5)
{
    hit(engine, 0x6806e1f4u, 0x8305003cu, r5);
    hit(engine, 0x6806e1f8u, 0x57390566u, 0x1234u);
    hit(engine, 0x6806e200u, 0xab780000u, 0x50001234u);
    hit(engine, 0x6806e204u, 0x4bffebd4u);
}

static void nk_context_save(int engine, uint32_t ewa, uint32_t key,
                            uint32_t value)
{
    hit(engine, 0x00f12b68u, 0x81010004u, ewa);
    hit(engine, 0x00f12b6cu, 0x9106010cu, key, value);
    hit(engine, 0x00f12b70u, 0x90460114u, key);
}

static void nk_context_restore(int engine, uint32_t ewa, uint32_t key,
    uint32_t value)
{
    hit(engine, 0x00f12c38u, 0x8106010cu, key);
    hit(engine, 0x00f12c40u, 0x91010004u, ewa, value);
    hit(engine, 0x00f12c44u, 0x839d0210u);
}

static void rac_scheduler_save(int engine, uint32_t key, uint32_t value)
{
    hit(engine, 0x00f245a0u, 0x810e0004u, 0x1fdfe000u);
    hit(engine, 0x00f245a4u, 0x9106010cu, key, value);
    hit(engine, 0x00f245a8u, 0x90460114u, key);
}

static void rac_open_step5(int engine)
{
    reset_complete(engine);
    context_save(engine, 0x68fff400u, 0x9000u);
    hit(engine, 0x6806e198u, 0x3c800020u);
    hit(engine, 0x6806e19cu, 0x408a0729u);
    hit(engine, 0x6806e8c4u, 0x0fff0001u, 0x68fff400u);
    nk_context_save(engine, 0x1fdfe000u, 0x1fdff100u, 0x9000u);
    nk_context_restore(engine, 0x1fdfe000u, 0x68fff400u, 0x9000u);
}

static void exception_entry(int engine, int commit_engine, uint32_t pre_r1,
                            uint32_t saved_pc, uint32_t handler_pc,
                            uint32_t vector = 0x18u)
{
    const uint32_t pc[] = { 0x6806d7b0u,0x6806d7b4u,0x6806d7b8u,
        0x6806d7bcu,0x6806d7c0u,0x6806d7c8u,0x6806d7ccu };
    const uint32_t op[] = { 0x903f0048u,0x803f004cu,0x63390020u,
        0x4d6b5a42u,0x409b0008u,0x4d9f0021u,0xb481fff8u };
    for (unsigned i = 0; i < 7; ++i)
        hit(engine, pc[i], op[i], i == 6 ? 0x2700u : 0,
            i == 6 ? pre_r1 : 0);
    const uint32_t frame_r1 = pre_r1 - 8u;
    hit(engine, 0x6806d7d0u, 0x93010002u, saved_pc, frame_r1);
    hit(engine, 0x6806d7d4u, 0x54c7053au, vector);
    hit(engine, 0x6806d7d8u, 0x7f1c382eu, 0x1000u, vector);
    hit(engine, 0x6806d7dcu, 0xb0c10006u, vector, frame_r1);
    hit(engine, 0x6806d7e0u, 0xab780000u, handler_pc);
    hit(commit_engine, 0x6806d7e4u, 0x7f001120u, handler_pc);
}

static void exception_bank_start(int engine, uint32_t pre_r1)
{
    const uint32_t pc[] = { 0x6806d7b0u,0x6806d7b4u,0x6806d7b8u,
        0x6806d7bcu,0x6806d7c0u,0x6806d7c8u,0x6806d7ccu };
    const uint32_t op[] = { 0x903f0048u,0x803f004cu,0x63390020u,
        0x4d6b5a42u,0x409b0008u,0x4d9f0021u,0xb481fff8u };
    for (unsigned i = 0; i < 7; ++i)
        hit(engine, pc[i], op[i], i == 6 ? 0x2700u : 0,
            i == 6 ? pre_r1 : 0);
}

static void inherited_exception_entry(int engine, int commit_engine,
                                      uint32_t pre_r1, uint32_t saved_pc,
                                      uint32_t handler_pc)
{
    const uint32_t frame_r1 = pre_r1 - 8u;
    hit(engine, 0x6806d7ccu, 0xb481fff8u, 0x2700u, pre_r1);
    hit(engine, 0x6806d7d0u, 0x93010002u, saved_pc, frame_r1);
    hit(engine, 0x6806d7d4u, 0x54c7053au, 0x18u);
    hit(engine, 0x6806d7d8u, 0x7f1c382eu, 0x1000u, 0x18u);
    hit(engine, 0x6806d7dcu, 0xb0c10006u, 0x18u, frame_r1);
    hit(engine, 0x6806d7e0u, 0xab780000u, handler_pc);
    hit(commit_engine, 0x6806d7e4u, 0x7f001120u, handler_pc);
}

static void rte_route(int arm_engine, int close_engine, uint32_t frame_r1,
                      uint32_t target, bool generic)
{
    hit(arm_engine, 0x6806c6a0u, 0x7ca803a6u, 0x6806c6acu);
    hit(arm_engine, 0x6806c6a4u, 0x80610002u, frame_r1);
    hit(arm_engine, 0x6806c6a8u, 0x4e800021u);
    hit(arm_engine, 0x6806c6acu, 0x38210004u, frame_r1);
    hit(arm_engine, 0x6806c6b0u, 0x38210008u, frame_r1 + 4u);
    hit(arm_engine, 0x6806c6b4u, 0x4bfffd39u);
    hit(arm_engine, 0x6806c3ecu, 0x80ff0818u);
    hit(arm_engine, 0x6806c3f0u, 0x5486d884u);
    hit(arm_engine, 0x6806c3f4u, 0x7ce903a6u);
    if (generic)
        generic_switch(arm_engine, 0x20u, 0x0000u);
    else
        hit(arm_engine, 0x6806c490u, 0x4d9e0020u);
    hit(close_engine, 0x6806c6b8u, 0xab630000u, target);
    hit(close_engine, 0x6806c6bcu, 0x7c781b78u, target);
}

static void rte_format0_route(int arm_engine, int close_engine,
                              uint32_t frame_r1, uint32_t target,
                              bool retry = false, bool omit_no_change = false)
{
    hit(arm_engine, 0x6806c68cu, 0xa0810006u, frame_r1);
    hit(arm_engine, 0x6806c690u, 0x7fe5fb78u, 0x68fff000u);
    hit(arm_engine, 0x6806c694u, 0x5085b6bau, 0x0000u, 0x68fff000u);
    if (retry)
        hit(arm_engine, 0x6806c694u, 0x5085b6bau, 0x0000u, 0x68fff000u);
    hit(arm_engine, 0x6806c698u, 0x80a50830u, 0x68fff000u);
    hit(arm_engine, 0x6806c69cu, 0xa0810000u, frame_r1);
    hit(arm_engine, 0x6806c6a0u, 0x7ca803a6u, 0x6806c6b0u);
    hit(arm_engine, 0x6806c6a4u, 0x80610002u, frame_r1);
    hit(arm_engine, 0x6806c6a8u, 0x4e800021u);
    hit(arm_engine, 0x6806c6b0u, 0x38210008u, frame_r1);
    hit(arm_engine, 0x6806c6b4u, 0x4bfffd39u);
    hit(arm_engine, 0x6806c3ecu, 0x80ff0818u);
    hit(arm_engine, 0x6806c3f0u, 0x5486d884u);
    hit(arm_engine, 0x6806c3f4u, 0x7ce903a6u);
    if (!omit_no_change)
        hit(arm_engine, 0x6806c490u, 0x4d9e0020u);
    hit(close_engine, 0x6806c6b8u, 0xab630000u, target);
    if (retry)
        hit(close_engine, 0x6806c6b8u, 0xab630000u, target);
    hit(close_engine, 0x6806c6bcu, 0x7c781b78u, target);
}

static void rte_format0_finish(int engine, uint32_t frame_r1, uint32_t target)
{
    hit(engine, 0x6806c6b0u, 0x38210008u, frame_r1);
    hit(engine, 0x6806c6b4u, 0x4bfffd39u);
    hit(engine, 0x6806c3ecu, 0x80ff0818u);
    hit(engine, 0x6806c3f0u, 0x5486d884u);
    hit(engine, 0x6806c3f4u, 0x7ce903a6u);
    hit(engine, 0x6806c490u, 0x4d9e0020u);
    hit(engine, 0x6806c6b8u, 0xab630000u, target);
    hit(engine, 0x6806c6bcu, 0x7c781b78u, target);
}

static void rte_finish(int engine, uint32_t frame_r1, uint32_t target)
{
    hit(engine, 0x6806c6a8u, 0x4e800021u);
    hit(engine, 0x6806c6acu, 0x38210004u, frame_r1);
    hit(engine, 0x6806c6b0u, 0x38210008u, frame_r1 + 4u);
    hit(engine, 0x6806c6b4u, 0x4bfffd39u);
    hit(engine, 0x6806c3ecu, 0x80ff0818u);
    hit(engine, 0x6806c3f0u, 0x5486d884u);
    hit(engine, 0x6806c3f4u, 0x7ce903a6u);
    hit(engine, 0x6806c490u, 0x4d9e0020u);
    hit(engine, 0x6806c6b8u, 0xab630000u, target);
    hit(engine, 0x6806c6bcu, 0x7c781b78u, target);
}

static void rte_tail_before_commit(int engine, uint32_t frame_r1,
                                   uint32_t target)
{
    hit(engine, 0x6806c6a0u, 0x7ca803a6u, 0x6806c6acu);
    hit(engine, 0x6806c6a4u, 0x80610002u, frame_r1);
    hit(engine, 0x6806c6a8u, 0x4e800021u);
    hit(engine, 0x6806c6acu, 0x38210004u, frame_r1);
    hit(engine, 0x6806c6b0u, 0x38210008u, frame_r1 + 4u);
    hit(engine, 0x6806c6b4u, 0x4bfffd39u);
    hit(engine, 0x6806c3ecu, 0x80ff0818u);
    hit(engine, 0x6806c3f0u, 0x5486d884u);
    hit(engine, 0x6806c3f4u, 0x7ce903a6u);
    hit(engine, 0x6806c490u, 0x4d9e0020u);
    hit(engine, 0x6806c6b8u, 0xab630000u, target);
}

static void fe01_return(int engine, uint32_t frame_r1, uint32_t target)
{
    hit(engine, 0x6806e6ccu, 0x38210008u, frame_r1);
    hit(engine, 0x6806e6d0u, 0x48000040u);
    hit(engine, 0x6806c6b0u, 0x38210008u, frame_r1 + 8u);
    hit(engine, 0x6806c6b4u, 0x4bfffd39u);
    hit(engine, 0x6806c3ecu, 0x80ff0818u);
    hit(engine, 0x6806c3f0u, 0x5486d884u);
    hit(engine, 0x6806c3f4u, 0x7ce903a6u);
    hit(engine, 0x6806c490u, 0x4d9e0020u);
    hit(engine, 0x6806c6b8u, 0xab630000u, target);
    hit(engine, 0x6806c6bcu, 0x7c781b78u, target);
}

static void rts_complete(int load_engine, int successor_engine, uint32_t r1,
                         uint32_t old_r24, uint32_t returned_r24)
{
    hit(load_engine, 0x680a73a8u, 0x83010000u, r1, old_r24);
    hit(successor_engine, 0x680a73acu, 0x4bfc09f4u, returned_r24, r1);
}

static void aline_continuation_slot(int arm_engine, int store_engine,
                                    uint32_t frame_r1, uint32_t saved_pc,
                                    bool dfde, bool retry = false)
{
    const uint32_t cursor = dfde ? 0x5000dfe0u : 0x5000dfc0u;
    const uint32_t base = frame_r1 - (dfde ? 16u : 8u);
    const uint32_t displacement = dfde ? 0x14u : 0x0cu;
    hit(arm_engine, 0x680616ccu, 0xacd80002u, cursor);
    if (retry)
        hit(arm_engine, 0x680616ccu, 0xacd80002u, cursor);
    hit(store_engine, 0x680616d0u, 0x7c81d92eu,
        saved_pc + 2u, base, displacement);
    if (retry)
        hit(store_engine, 0x680616d0u, 0x7c81d92eu,
            saved_pc + 2u, base, displacement);
    hit(store_engine, 0x680616d4u, 0x50dd1b78u);
}

static void aline_rts_retire(int load_engine, int tail_engine,
                             uint32_t frame_r1, uint32_t continuation)
{
    hit(load_engine, 0x680a73a8u, 0x83010000u, frame_r1 + 4u);
    hit(tail_engine, 0x680a73acu, 0x4bfc09f4u,
        continuation, frame_r1 + 4u);
    hit(tail_engine, 0x68067da0u, 0xab780000u, continuation);
    hit(tail_engine, 0x68067da4u, 0x531da2d6u, continuation);
    hit(tail_engine, 0x68067da8u, 0x7ee903a6u, 0x1234u);
    hit(tail_engine, 0x68067dacu, 0x537d1b78u, 0x5678u, 0x9abcu);
    hit(tail_engine, 0x68067db0u, 0x7fa803a6u, 0x9abcu);
    hit(tail_engine, 0x68067db4u, 0xaf780002u, continuation);
    hit(tail_engine, 0x68067db8u, 0x38210004u, frame_r1 + 4u);
    hit(tail_engine, 0x68067dbcu, 0x4d850420u);
}

static void aline_rtd_slot(int engine, uint32_t frame_r1, uint32_t handler)
{
    hit(engine, 0x680616ccu, 0xacd80002u, 0x5000dfceu);
    hit(engine, 0x680616d0u, 0x7c81d92eu, handler, frame_r1 - 8u, 8u);
    hit(engine, 0x680616d4u, 0x50dd1b78u);
}

static void aline_rtd_route(int engine, uint32_t frame_r1, uint32_t handler,
                            uint32_t immediate = 4u)
{
    hit(engine, 0x680a73a0u, 0x83010000u, frame_r1);
    hit(engine, 0x680a73a4u, 0x4bfc0a3cu, handler, frame_r1);
    hit(engine, 0x68067de0u, 0xa8d80000u, handler);
    hit(engine, 0x68067de4u, 0x531da2d6u, handler);
    hit(engine, 0x68067de8u, 0x7ee903a6u, 0x1234u);
    hit(engine, 0x68067decu, 0x50dd1b78u, 0x5678u, 0x9abcu);
    hit(engine, 0x68067df0u, 0x7fa803a6u, 0x9abcu);
    hit(engine, 0x68067df4u, 0x7c21da14u, frame_r1, immediate);
    hit(engine, 0x68067df8u, 0xaf780002u, handler);
    hit(engine, 0x68067dfcu, 0x38210004u, frame_r1 + 4u);
    hit(engine, 0x68067e00u, 0x4d850420u);
}

static void ordinary_jsr_call(int producer_engine, int commit_engine,
                              uint32_t target, uint32_t pre_r1)
{
    hit(producer_engine, 0x68067e0cu, 0x3b180002u, 0x50066592u);
    hit(producer_engine, 0x68067e10u, 0xab630000u, target);
    hit(producer_engine, 0x68067e14u, 0x507da2d6u, target);
    hit(producer_engine, 0x68067e18u, 0x537d1b78u, 0x1234u);
    hit(producer_engine, 0x68067e1cu, 0x7ee903a6u, 0x5678u);
    hit(producer_engine, 0x68067e20u, 0x7fa803a6u, 0x9abcu);
    hit(producer_engine, 0x68067e24u, 0xab630002u, target);
    hit(producer_engine, 0x68067e28u, 0x9701fffcu,
        0x50066594u, pre_r1);
    hit(commit_engine, 0x68067e2cu, 0x3b030002u, target);
}

static void inner_jsr_call(int producer_engine, int commit_engine,
                           uint32_t pre_r1)
{
    hit(producer_engine, 0x68067e0cu, 0x3b180002u, 0x50008b30u);
    hit(producer_engine, 0x68067e10u, 0xab630000u, 0x50092060u);
    hit(producer_engine, 0x68067e14u, 0x507da2d6u, 0x50092060u);
    hit(producer_engine, 0x68067e18u, 0x537d1b78u, 0x1234u);
    hit(producer_engine, 0x68067e1cu, 0x7ee903a6u, 0x5678u);
    hit(producer_engine, 0x68067e20u, 0x7fa803a6u, 0x9abcu);
    hit(producer_engine, 0x68067e24u, 0xab630002u, 0x50092060u);
    hit(producer_engine, 0x68067e28u, 0x9701fffcu,
        0x50008b32u, pre_r1);
    hit(commit_engine, 0x68067e2cu, 0x3b030002u, 0x50092060u);
}

static void evidence_jsr_call(int producer_engine, int commit_engine,
                              uint32_t producer, uint32_t target,
                              uint32_t pre_r1)
{
    hit(producer_engine, 0x68067e0cu, 0x3b180002u, producer);
    hit(producer_engine, 0x68067e10u, 0xab630000u, target);
    hit(producer_engine, 0x68067e14u, 0x507da2d6u, target);
    hit(producer_engine, 0x68067e18u, 0x537d1b78u, 0x1234u);
    hit(producer_engine, 0x68067e1cu, 0x7ee903a6u, 0x5678u);
    hit(producer_engine, 0x68067e20u, 0x7fa803a6u, 0x9abcu);
    hit(producer_engine, 0x68067e24u, 0xab630002u, target);
    hit(producer_engine, 0x68067e28u, 0x9701fffcu, producer + 2u, pre_r1);
    hit(commit_engine, 0x68067e2cu, 0x3b030002u, target);
}

static void evidence_pc_relative_jsr_call(int producer_engine, int commit_engine,
                                          uint32_t producer, uint32_t pre_r1)
{
    hit(producer_engine, 0x68067d70u, 0x3b180002u, producer);
    hit(producer_engine, 0x68067d74u, 0x9701fffcu, producer + 2u, pre_r1);
    hit(commit_engine, 0x68067d78u, 0x7f78daeeu);
}

static void base_selection_chain(int engine, uint32_t ram_size = 0x10000000u,
                                 uint32_t threshold = 0x00200000u,
                                 uint32_t selected = 0x00180000u)
{
    const uint32_t pc[] = {
        0x68097170u,0x68097174u,0x68060fc0u,0x68060fc4u,0x68060fc8u,
        0x68086438u,0x6808643cu,0x68066440u,0x68066444u,0x68066448u,
        0x6806644cu,0x68066450u,0x68066454u,0x68066458u,0x6806645cu,
        0x680b2060u,0x680b2064u,0x680971e0u,0x68060fa4u,
        0x68060fb4u,0x68060fb8u };
    const uint32_t op[] = {
        0x7c96d82eu,0x4bfc9e4cu,0xaf780002u,0x7de40415u,0x537d1b78u,
        0x7de47b78u,0x4bfe0004u,0xaf780004u,0x80d8fffcu,0x537d1b78u,
        0x7fa803a6u,0x7c862411u,0xaf780002u,0x7c862014u,0x4ca80020u,
        0x3878000cu,0x4bfb5e80u,0xaf780004u,0x8098fffcu,
        0x7de40415u,0x4ca80020u };
    uint32_t a[21] = {}, b[21] = {};
    a[0] = 0x00100000u; b[0] = 4u;
    a[1] = ram_size; a[2] = 0x50000626u;
    a[3] = ram_size; a[4] = ram_size;
    b[5] = ram_size; a[6] = ram_size;
    a[7] = 0x5000062au; a[8] = 0x5000062eu;
    a[11] = threshold;
    a[15] = 0x50000632u; a[16] = 0x5000063eu;
    a[17] = 0x50000640u; a[18] = 0x50000644u;
    a[19] = selected; a[20] = selected;
    for (unsigned i = 0; i < 21; ++i) hit(engine, pc[i], op[i], a[i], b[i]);
}

static void relocation_chain(int engine, uint32_t loaded_r4,
                             uint32_t final_r1 = 0x101827fcu)
{
    hit(engine, 0x680972f8u, 0x80210000u, 0x2600u);
    hit(engine, 0x680972fcu, 0x4bfced88u, 0x2700u);
    base_selection_chain(engine);
    hit(engine, 0x680633ccu, 0x7c812378u, 0x2800u);
    hit(engine, 0x680633d0u, 0x4ca80020u, 0x2800u);
    hit(engine, 0x680efeb0u, 0x80960000u, 0x00100004u);
    hit(engine, 0x680efeb4u, 0x4bf74b34u, loaded_r4, 0x00100004u);
    hit(engine, 0x680649f4u, 0x7c240a14u, loaded_r4, 0x2800u);
    hit(engine, 0x680649f8u, 0x4ca80020u, 0x10182800u);
    hit(engine, 0x680613f4u, 0x9481fffcu, 0x1234u, 0x10182800u);
    hit(engine, 0x680613f8u, 0x4ca80020u, final_r1);
}

static void a6_link(int engine, uint32_t old_a6, uint32_t pre_r1,
                    bool retry = false)
{
    const uint32_t pc[] = {0x680661c0u,0x680661c4u,0x680661c8u,
        0x680661ccu,0x680661d0u,0x680661d4u,0x680661d8u};
    const uint32_t op[] = {0x96c1fffcu,0x509d1b78u,0x7fa803a6u,
        0x7c360b78u,0x7c21da14u,0xaf780002u,0x4ca80020u};
    for (unsigned i = 0; i < 7; ++i) {
        uint32_t a = 0, b = 0;
        if (i == 0) { a = old_a6; b = pre_r1; }
        if (i == 3) { a = old_a6; b = pre_r1 - 4u; }
        if (i == 4) a = pre_r1 - 4u;
        hit(engine, pc[i], op[i], a, b);
        if (retry && i == 2) hit(engine, pc[i], op[i], a, b);
    }
}

static void a6_generic_unlk(int engine, uint32_t frame_a6,
                            uint32_t loaded_a6)
{
    const uint32_t pc[] = {0x680661e0u,0x680661e4u,0x680661e8u,
        0x680661ecu,0x680661f0u,0x680661f4u};
    const uint32_t op[] = {0x537d1b78u,0x7fa803a6u,0xaf780002u,
        0x38360004u,0x7c761b78u,0x4ca80020u};
    for (unsigned i = 0; i < 6; ++i)
        hit(engine, pc[i], op[i], i == 3 || i == 4 ? frame_a6 : 0,
            i == 4 ? loaded_a6 : 0);
}

static void a6_optimized_unlk(int engine, uint32_t frame_a6,
                              uint32_t loaded_a6)
{
    const uint32_t pc[] = {0x68068854u,0x68068858u,0x6806885cu,
        0x68068860u,0x68068864u,0x68068868u,0x6806886cu,0x68068870u};
    const uint32_t op[] = {0x80760000u,0x419a0064u,0x537d1b78u,
        0x7fa803a6u,0xaf780002u,0x38360004u,0x7c761b78u,0x4ca80020u};
    for (unsigned i = 0; i < 8; ++i) {
        uint32_t a = 0, b = 0;
        if (i == 0 || i == 5 || i == 6) a = frame_a6;
        if (i == 1) a = loaded_a6;
        if (i == 6) b = loaded_a6;
        hit(engine, pc[i], op[i], a, b);
    }
}

static void activation_return(int engine, uint32_t frame_a6,
                              uint32_t continuation = 0x50008b32u)
{
    hit(engine, 0x68068854u, 0x80760000u, frame_a6);
    hit(engine, 0x68068858u, 0x419a0064u, 0u);
    hit(engine, 0x680688bcu, 0x83160004u, frame_a6);
    hit(engine, 0x680688c0u, 0x38360008u, frame_a6, continuation);
    hit(engine, 0x680688c4u, 0xab780000u,
        continuation, frame_a6 + 8u);
    hit(engine, 0x680688c8u, 0x531da2d6u, continuation);
    hit(engine, 0x680688ccu, 0x537d1b78u);
    hit(engine, 0x680688d0u, 0x7fa803a6u);
    hit(engine, 0x680688d4u, 0xaf780002u);
    hit(engine, 0x680688d8u, 0x7c761b78u, 0x2900u);
}

static void a5_route_a(int engine, uint32_t cursor, bool fail = false)
{
    const uint32_t pc[] = {0x68065960u,0x68065964u,0x680661fcu,
        0x68066200u,0x68066204u,0x68066208u,0x6806620cu,0x68066210u};
    const uint32_t op[] = {0x7c350b78u,0x48000898u,0xac980002u,
        0x7c21da14u,0x509d1b78u,0x7fa803a6u,0xaf780002u,0x4ca80020u};
    for (unsigned i = 0; i < 8; ++i)
        hit(engine, pc[i], op[i], 0, i == 0 ? cursor : 0);
    if (fail) hit(engine, 0x68066214u, 0x48006f00u);
}

static void a5_route_b(int engine, uint32_t cursor, bool fail = false,
                       bool retry = false)
{
    const uint32_t pc[] = {0x68065968u,0x6806596cu,0x6806621cu,
        0x68066220u,0x68066224u,0x68066228u,0x6806622cu,
        0x68066230u,0x68066234u};
    const uint32_t op[] = {0x7c350b78u,0x480008b0u,0xaf780004u,
        0x8098fffcu,0x537d1b78u,0x7fa803a6u,0xaf780002u,
        0x7c212214u,0x4ca80020u};
    for (unsigned i = 0; i < 9; ++i) {
        hit(engine, pc[i], op[i], 0, i == 0 ? cursor : 0);
        if (retry && i == 3) hit(engine, pc[i], op[i]);
    }
    if (fail) hit(engine, 0x68066238u, 0x48006edcu);
}

static void a5_return_tail(int engine, uint32_t cursor)
{
    hit(engine, 0x68065970u, 0x38350004u, cursor);
    hit(engine, 0x68065974u, 0x4bffd9ecu);
    const uint32_t pc[] = {0x68063360u,0x68063364u,0x68063368u,
        0x6806336cu,0x68063370u};
    const uint32_t op[] = {0x537d1b78u,0x7fa803a6u,0xaf780002u,
        0x7c751b78u,0x4ca80020u};
    for (unsigned i = 0; i < 5; ++i)
        hit(engine, pc[i], op[i], i == 3 ? cursor : 0,
            i == 3 ? 0x1234u : 0);
}

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    if (!strncmp(argv[1], "gate-", 5)) {
        int expected = 0;
        if (!strcmp(argv[1], "gate-default")) {
            unsetenv("NS_M18_DR_STACK_TRANSITIONS");
        } else if (!strcmp(argv[1], "gate-one")) {
            setenv("NS_M18_DR_STACK_TRANSITIONS", "1", 1);
            expected = 1;
        } else if (!strcmp(argv[1], "gate-on")) {
            setenv("NS_M18_DR_STACK_TRANSITIONS", "on", 1);
            expected = 1;
        } else if (!strcmp(argv[1], "gate-true")) {
            setenv("NS_M18_DR_STACK_TRANSITIONS", "true", 1);
            expected = 1;
        } else if (!strcmp(argv[1], "gate-zero")) {
            setenv("NS_M18_DR_STACK_TRANSITIONS", "0", 1);
        } else if (!strcmp(argv[1], "gate-off")) {
            setenv("NS_M18_DR_STACK_TRANSITIONS", "off", 1);
        } else if (!strcmp(argv[1], "gate-false")) {
            setenv("NS_M18_DR_STACK_TRANSITIONS", "false", 1);
        } else if (!strcmp(argv[1], "gate-unknown")) {
            setenv("NS_M18_DR_STACK_TRANSITIONS", "enabled", 1);
        } else {
            return 4;
        }
        const int enabled = ns_dr_stack_transition_observe_enabled();
        if (!enabled) {
            if (ns_dr_host_reentry_enter() != 0) return 5;
            ns_dr_stack_transition_instruction(NS_DR_STACK_ENGINE_JIT,
                0x680689a0u, 0x3821fffcu, 0x1000u, 0, 0);
            ns_dr_boundary_report();
        }
        return enabled == expected ? 0 : 3;
    }
    setenv("NS_M18_DR_STACK_TRANSITIONS", "1", 1);
    if (!ns_dr_stack_transition_observe_enabled()) return 3;
    if (!strcmp(argv[1], "sequential")) {
        hit(NS_DR_STACK_ENGINE_JIT, 0x680689a0u, 0x3821fffcu, 0x1000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680689a4u, 0x48000019u);
    } else if (!strcmp(argv[1], "a6-optimized-parity")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        a6_link(NS_DR_STACK_ENGINE_JIT, 0x9000u, 0x8000u, true);
        a6_optimized_unlk(NS_DR_STACK_ENGINE_INTERP, 0x7ffcu, 0x9000u);
    } else if (!strcmp(argv[1], "a6-generic-unknown")) {
        reset_complete(NS_DR_STACK_ENGINE_INTERP);
        a6_link(NS_DR_STACK_ENGINE_INTERP, 0x9000u, 0x8000u);
        a6_generic_unlk(NS_DR_STACK_ENGINE_JIT, 0x7ffcu, 0x9000u);
    } else if (!strcmp(argv[1], "a6-nested")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        a6_link(NS_DR_STACK_ENGINE_JIT, 0x9000u, 0x8000u);
        a6_link(NS_DR_STACK_ENGINE_INTERP, 0x7ffcu, 0x7000u);
        a6_optimized_unlk(NS_DR_STACK_ENGINE_JIT, 0x6ffcu, 0x7ffcu);
        a6_optimized_unlk(NS_DR_STACK_ENGINE_INTERP, 0x7ffcu, 0x9000u);
    } else if (!strcmp(argv[1], "a6-numeric-mismatch")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        a6_link(NS_DR_STACK_ENGINE_JIT, 0x9000u, 0x8000u);
        a6_optimized_unlk(NS_DR_STACK_ENGINE_JIT, 0x7ffcu, 0x9004u);
    } else if (!strcmp(argv[1], "a6-wrong-order")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680661c0u, 0x96c1fffcu,
            0x9000u, 0x8000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680661c8u, 0x7fa803a6u);
    } else if (!strcmp(argv[1], "a6-wrong-opcode")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680661c0u, 0x96c1fffcu,
            0x9000u, 0x8000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680661c4u, 0x60000000u);
    } else if (!strcmp(argv[1], "a6-engine-mismatch")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680661c0u, 0x96c1fffcu,
            0x9000u, 0x8000u);
        hit(NS_DR_STACK_ENGINE_INTERP, 0x680661c4u, 0x509d1b78u);
    } else if (!strcmp(argv[1], "a6-overlap")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680661c0u, 0x96c1fffcu,
            0x9000u, 0x8000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68068854u, 0x80760000u, 0x7000u);
    } else if (!strcmp(argv[1], "a6-foreign-no-revive")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        a6_link(NS_DR_STACK_ENGINE_JIT, 0x9000u, 0x8000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680633acu, 0x7c761b78u, 0x9000u);
        a6_optimized_unlk(NS_DR_STACK_ENGINE_JIT, 0x7ffcu, 0x9000u);
    } else if (!strcmp(argv[1], "a6-writer-opcode-mismatch")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        a6_link(NS_DR_STACK_ENGINE_JIT, 0x9000u, 0x8000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680633acu, 0x60000000u, 0x9000u);
    } else if (!strcmp(argv[1], "a5-complete-jit")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        a5_route_a(NS_DR_STACK_ENGINE_JIT, 0x8000u);
        a5_route_b(NS_DR_STACK_ENGINE_JIT, 0x7000u, false, true);
        a5_return_tail(NS_DR_STACK_ENGINE_JIT, 0x7000u);
    } else if (!strcmp(argv[1], "a5-complete-interp")) {
        reset_complete(NS_DR_STACK_ENGINE_INTERP);
        a5_route_b(NS_DR_STACK_ENGINE_INTERP, 0x7000u);
        a5_return_tail(NS_DR_STACK_ENGINE_INTERP, 0x7000u);
    } else if (!strcmp(argv[1], "a5-helper-interleaving")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        a5_route_a(NS_DR_STACK_ENGINE_JIT, 0x8000u);
        hit(NS_DR_STACK_ENGINE_INTERP, 0x68067d74u, 0x9701fffcu,
            0x50000222u, 0x7800u);
        hit(NS_DR_STACK_ENGINE_INTERP, 0x68067d78u, 0x7f78daeeu);
        a5_route_b(NS_DR_STACK_ENGINE_JIT, 0x7000u);
        hit(NS_DR_STACK_ENGINE_INTERP, 0x68067d24u, 0x9701fffcu,
            0x50000333u, 0x6800u);
        hit(NS_DR_STACK_ENGINE_INTERP, 0x68067d28u, 0x537d1b78u);
        a5_return_tail(NS_DR_STACK_ENGINE_JIT, 0x7000u);
    } else if (!strcmp(argv[1], "a5-fail-branch")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        a5_route_b(NS_DR_STACK_ENGINE_JIT, 0x7000u, true);
    } else if (!strcmp(argv[1], "a5-wrong-order")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68065968u, 0x7c350b78u, 0, 0x7000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68066220u, 0x8098fffcu);
    } else if (!strcmp(argv[1], "a5-wrong-opcode")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68065968u, 0x7c350b78u, 0, 0x7000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806596cu, 0x60000000u);
    } else if (!strcmp(argv[1], "a5-engine-mismatch")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68065968u, 0x7c350b78u, 0, 0x7000u);
        hit(NS_DR_STACK_ENGINE_INTERP, 0x6806596cu, 0x480008b0u);
    } else if (!strcmp(argv[1], "a5-wrong-value")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        a5_route_b(NS_DR_STACK_ENGINE_JIT, 0x7000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68065970u, 0x38350004u, 0x7004u);
    } else if (!strcmp(argv[1], "a5-pending")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68065968u, 0x7c350b78u, 0, 0x7000u);
    } else if (!strcmp(argv[1], "a5-foreign-no-revive")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        a5_route_b(NS_DR_STACK_ENGINE_JIT, 0x7000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806334cu, 0x7c952378u, 0x7000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68065974u, 0x4bffd9ecu);
    } else if (!strcmp(argv[1], "abandon")) {
        hit(NS_DR_STACK_ENGINE_INTERP, 0x680689a0u, 0x3821fffcu, 0x1000u);
        hit(NS_DR_STACK_ENGINE_INTERP, 0x6806d114u, 0x48000000u);
    } else if (!strcmp(argv[1], "pending")) {
        hit(NS_DR_STACK_ENGINE_JIT, 0x680689a0u, 0x3821fffcu, 0x1000u);
    } else if (!strcmp(argv[1], "reject")) {
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806f908u, 0x38210001u, 0x1000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806f90cu, 0x7c2903a6u);
    } else if (!strcmp(argv[1], "census-reject")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067bc4u, 0x7ce01d2au, 1u, 2u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067bc8u, 0x4ca80020u);
    } else if (!strcmp(argv[1], "tuple-overflow")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        for (uint32_t i = 0; i <= 16384u; ++i) {
            hit(NS_DR_STACK_ENGINE_JIT, 0x680689a0u, 0x3821fffcu, i);
            hit(NS_DR_STACK_ENGINE_JIT, 0x680689a4u, 0x48000019u);
        }
    } else if (!strcmp(argv[1], "identity")) {
        exact_identity = false;
        hit(NS_DR_STACK_ENGINE_JIT, 0x680689a0u, 0x3821fffcu, 0x1000u);
    } else if (!strcmp(argv[1], "opcode")) {
        hit(NS_DR_STACK_ENGINE_INTERP, 0x680689a0u, 0x60000000u);
    } else if (!strcmp(argv[1], "generic")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        generic_switch(NS_DR_STACK_ENGINE_JIT, 0x20u, 0x2000u);
    } else if (!strcmp(argv[1], "generic-pre-reset-arm")) {
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c414u, 0x7c862378u, 0x1000u);
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        generic_switch(NS_DR_STACK_ENGINE_JIT, 0x20u, 0x2000u);
    } else if (!strcmp(argv[1], "generic-superseded-arm")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c414u, 0x7c862378u, 0x2700u);
        generic_switch(NS_DR_STACK_ENGINE_JIT, 0x20u, 0x2000u);
    } else if (!strcmp(argv[1], "reset-orphan-dispatch-tail")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e9d8u, 0xab780000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e9dcu, 0x537d1b78u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e9e0u, 0x7fa903a6u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e9e4u, 0xaf780002u);
    } else if (!strcmp(argv[1], "bank-matrix")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        generic_switch(NS_DR_STACK_ENGINE_JIT, 0x20u, 0x0000u);
        generic_switch(NS_DR_STACK_ENGINE_JIT, 0x00u, 0x2000u);
        generic_switch(NS_DR_STACK_ENGINE_JIT, 0x20u, 0x3000u);
        generic_switch(NS_DR_STACK_ENGINE_JIT, 0x30u, 0x0000u);
        generic_switch(NS_DR_STACK_ENGINE_JIT, 0x00u, 0x3000u);
    } else if (!strcmp(argv[1], "bank-mismatch")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        generic_switch(NS_DR_STACK_ENGINE_JIT, 0x00u, 0x3000u);
    } else if (!strcmp(argv[1], "context-receipt-jit")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        context_save(NS_DR_STACK_ENGINE_JIT, 0x10000u, 0x9000u);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        context_restore(NS_DR_STACK_ENGINE_JIT, 0x10000u, 0x9000u);
        context_restore(NS_DR_STACK_ENGINE_JIT, 0x10000u, 0x9000u);
    } else if (!strcmp(argv[1], "context-receipt-interp")) {
        reset_complete(NS_DR_STACK_ENGINE_INTERP);
        context_save(NS_DR_STACK_ENGINE_INTERP, 0x11000u, 0x9100u);
        select_unknown_usp(NS_DR_STACK_ENGINE_INTERP);
        context_restore(NS_DR_STACK_ENGINE_INTERP, 0x11000u, 0x9100u);
    } else if (!strcmp(argv[1], "context-receipt-supersede")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        context_save(NS_DR_STACK_ENGINE_JIT, 0x12000u, 0x9200u);
        context_save(NS_DR_STACK_ENGINE_INTERP, 0x12000u, 0x9300u);
        context_restore(NS_DR_STACK_ENGINE_INTERP, 0x12000u, 0x9300u);
    } else if (!strcmp(argv[1], "context-receipt-cancels-correlation")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        context_save(NS_DR_STACK_ENGINE_JIT, 0x12500u, 0x9250u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d24u, 0x9701fffcu,
            0x1234u, 0x4004u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d28u, 0x537d1b78u);
        context_restore(NS_DR_STACK_ENGINE_INTERP, 0x12500u, 0x9250u);
        rts_complete(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x4000u, 0x1234u, 0x1234u);
    } else if (!strcmp(argv[1], "context-receipt-missing")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        context_restore(NS_DR_STACK_ENGINE_JIT, 0x13000u, 0x9400u);
    } else if (!strcmp(argv[1], "context-receipt-wrong-result")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        context_save(NS_DR_STACK_ENGINE_JIT, 0x14000u, 0x9500u);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        context_restore(NS_DR_STACK_ENGINE_JIT, 0x14000u, 0x9504u);
        rte_route(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_INTERP,
            0x1ff8u, 0x50001234u, false);
    } else if (!strcmp(argv[1], "context-receipt-cross-engine")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        context_save(NS_DR_STACK_ENGINE_JIT, 0x15000u, 0x9600u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e1a0u, 0x8023010cu, 0x15000u);
        hit(NS_DR_STACK_ENGINE_INTERP, 0x6806e1a4u, 0x807f0710u, 0x9600u, 0x15000u);
    } else if (!strcmp(argv[1], "context-receipt-overlap")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e190u, 0x9023010cu,
            0x9700u, 0x16000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e190u, 0x9023010cu,
            0x9704u, 0x16000u);
    } else if (!strcmp(argv[1], "context-receipt-no-revive")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        context_save(NS_DR_STACK_ENGINE_JIT, 0x16000u, 0x9700u);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        context_restore(NS_DR_STACK_ENGINE_JIT, 0xdead0000u, 0x9700u);
        context_restore(NS_DR_STACK_ENGINE_JIT, 0x16000u, 0x9700u);
        rte_route(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_INTERP,
            0x1ff8u, 0x50001234u, false);
    } else if (!strcmp(argv[1], "context-direct-reject-keeps-rac")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        nk_context_save(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x1fdff100u, 0x9000u);
        nk_context_restore(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x1fdff100u, 0x9000u);
        context_save(NS_DR_STACK_ENGINE_JIT, 0x68fff400u, 0x9000u);
        nk_context_save(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x1fdff100u, 0x9000u);
        context_restore(NS_DR_STACK_ENGINE_JIT, 0x68fff400u, 0x9000u);
        nk_context_restore(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x1fdff100u, 0x9000u);
    } else if (!strcmp(argv[1], "nk-context-jit")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        nk_context_save(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x68fff400u, 0x103ffe60u);
        nk_context_restore(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x68fff400u, 0x103ffe60u);
    } else if (!strcmp(argv[1], "nk-context-interp")) {
        reset_complete(NS_DR_STACK_ENGINE_INTERP);
        nk_context_save(NS_DR_STACK_ENGINE_INTERP, 0x1fdfe000u,
            0x68fff400u, 0x103ffe60u);
        nk_context_restore(NS_DR_STACK_ENGINE_INTERP, 0x1fdfe000u,
            0x68fff400u, 0x103ffe60u);
    } else if (!strcmp(argv[1], "nk-context-retry")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x00f12b68u, 0x81010004u, 0x1fdfe000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x00f12b68u, 0x81010004u, 0x1fdfe000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x00f12b6cu, 0x9106010cu,
            0x68fff400u, 0x103ffe60u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x00f12b6cu, 0x9106010cu,
            0x68fff400u, 0x103ffe60u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x00f12b70u, 0x90460114u, 0x68fff400u);
    } else if (!strcmp(argv[1], "nk-context-cross-engine")) {
        hit(NS_DR_STACK_ENGINE_JIT, 0x00f12b68u, 0x81010004u, 0x1fdfe000u);
        hit(NS_DR_STACK_ENGINE_INTERP, 0x00f12b6cu, 0x9106010cu,
            0x68fff400u, 0x103ffe60u);
    } else if (!strcmp(argv[1], "nk-context-wrong-opcode")) {
        hit(NS_DR_STACK_ENGINE_JIT, 0x00f12b68u, 0x60000000u, 0x1fdfe000u);
    } else if (!strcmp(argv[1], "nk-context-wrong-order")) {
        hit(NS_DR_STACK_ENGINE_JIT, 0x00f12b6cu, 0x9106010cu,
            0x68fff400u, 0x103ffe60u);
    } else if (!strcmp(argv[1], "nk-context-wrong-key")) {
        hit(NS_DR_STACK_ENGINE_JIT, 0x00f12b68u, 0x81010004u, 0x1fdfe000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x00f12b6cu, 0x9106010cu,
            0x68fff400u, 0x103ffe60u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x00f12b70u, 0x90460114u, 0x68fff800u);
    } else if (!strcmp(argv[1], "nk-context-wrong-value")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        nk_context_save(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x68fff400u, 0x103ffe60u);
        nk_context_restore(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x68fff400u, 0x103ffe64u);
    } else if (!strcmp(argv[1], "nk-context-overlap")) {
        hit(NS_DR_STACK_ENGINE_JIT, 0x00f12b68u, 0x81010004u, 0x1fdfe000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x00f12c38u, 0x8106010cu, 0x68fff400u);
    } else if (!strcmp(argv[1], "nk-context-pending")) {
        hit(NS_DR_STACK_ENGINE_JIT, 0x00f12c38u, 0x8106010cu, 0x68fff400u);
    } else if (!strcmp(argv[1], "nk-context-skip")) {
        hit(NS_DR_STACK_ENGINE_JIT, 0x00f12c38u, 0x8106010cu, 0x68fff400u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x00f12c44u, 0x839d0210u);
    } else if (!strcmp(argv[1], "nk-context-alternating")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        nk_context_save(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x10000u, 0x9000u);
        nk_context_restore(NS_DR_STACK_ENGINE_INTERP, 0x1fdfe000u,
            0x20000u, 0xa000u);
        nk_context_save(NS_DR_STACK_ENGINE_INTERP, 0x1fdfe000u,
            0x20000u, 0xa100u);
        nk_context_restore(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x10000u, 0x9000u);
    } else if (!strcmp(argv[1], "nk-context-restore-a-save-b")) {
        nk_context_restore(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x10000u, 0x9000u);
        nk_context_save(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x20000u, 0xa000u);
    } else if (!strcmp(argv[1], "nk-context-reuse-capacity")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        for (unsigned i = 0; i < 9; ++i) {
            nk_context_save(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
                0x10000u, 0x9000u + i * 4u);
            nk_context_restore(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
                0x10000u, 0x9000u + i * 4u);
        }
    } else if (!strcmp(argv[1], "nk-context-retained-exception")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        nk_context_save(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x10000u, 0x1ff8u);
        nk_context_restore(NS_DR_STACK_ENGINE_INTERP, 0x1fdfe000u,
            0x20000u, 0xa000u);
        nk_context_save(NS_DR_STACK_ENGINE_INTERP, 0x1fdfe000u,
            0x20000u, 0xa100u);
        nk_context_restore(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x10000u, 0x1ff8u);
        rte_route(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x1ff8u, 0x50001234u, false);
    } else if (!strcmp(argv[1], "nk-context-bind-malformed")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x00f12b68u, 0x81010004u, 0x1fdfe000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x00f12b6cu, 0x9106010cu,
            0x10000u, 0x1ff8u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x00f12b70u, 0x90460114u, 0x20000u);
    } else if (!strcmp(argv[1], "nk-context-bind-foreign")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        /* Poison the zero-key lifetime, then establish a fresh typed bank.
         * The old frame must not be adopted by the later first valid key. */
        hit(NS_DR_STACK_ENGINE_JIT, 0x00f12b68u, 0x60000000u, 0x1fdfe000u);
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        nk_context_save(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x10000u, 0x1ff8u);
    } else if (!strcmp(argv[1], "nk-context-bind-mixed-evidence")) {
        nk_context_restore(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x20000u, 0xa000u);
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        nk_context_save(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x10000u, 0x1ff8u);
    } else if (!strcmp(argv[1], "nk-context-second-key")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        nk_context_save(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x10000u, 0x1ff8u);
        nk_context_restore(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x10000u, 0x1ff8u);
        nk_context_restore(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x20000u, 0x2ff8u);
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        nk_context_save(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x20000u, 0x2ff8u);
        rte_route(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_INTERP,
            0x1ff8u, 0x50001234u, false);
    } else if (!strcmp(argv[1], "nk-context-unknown-overwrite")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        nk_context_save(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x10000u, 0x9000u);
        nk_context_restore(NS_DR_STACK_ENGINE_INTERP, 0x1fdfe000u,
            0x20000u, 0xa100u);
        nk_context_save(NS_DR_STACK_ENGINE_INTERP, 0x1fdfe000u,
            0x20000u, 0xa100u);
        nk_context_restore(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x20000u, 0xa100u);
    } else if (!strcmp(argv[1], "nk-context-boundary-drift")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        nk_context_save(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x10000u, 0x9000u);
        nk_context_restore(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x10000u, 0x9000u);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        nk_context_restore(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x10000u, 0x9000u);
    } else if (!strcmp(argv[1], "nk-context-scoped-child")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        context_save(NS_DR_STACK_ENGINE_JIT, 0x68fff400u, 0x9000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e198u, 0x3c800020u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e19cu, 0x408a0729u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e8c4u, 0x0fff0001u, 0x68fff400u);
        nk_context_save(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x1fdff100u, 0x9000u);
        nk_context_restore(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x68fff400u, 0x9000u);
        nk_context_save(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x68fff400u, 0x9100u);
        nk_context_restore(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x1fdff100u, 0x9000u);
        context_restore(NS_DR_STACK_ENGINE_JIT, 0x68fff400u, 0x9100u);
    } else if (!strcmp(argv[1], "nk-context-rfi-census") ||
               !strcmp(argv[1], "nk-context-rfi-census-interp") ||
               !strcmp(argv[1], "nk-context-rfi-value-mismatch") ||
               !strcmp(argv[1], "nk-context-rfi-preload-mismatch")) {
        const int rail = !strcmp(argv[1], "nk-context-rfi-census-interp") ?
            NS_DR_STACK_ENGINE_INTERP : NS_DR_STACK_ENGINE_JIT;
        reset_complete(rail);
        /* Broad relocated RFI traffic without the authenticated scoped cohort
         * is counted only as absent evidence. */
        ns_dr_rac_rfi_committed(0x00f24524u, 0x50001234u, 0x6806e1a0u, 0);
        context_save(rail, 0x68fff400u, 0x9000u);
        hit(rail, 0x6806e198u, 0x3c800020u);
        hit(rail, 0x6806e19cu, 0x408a0729u);
        hit(rail, 0x6806e8c4u, 0x0fff0001u, 0x68fff400u);
        nk_context_save(rail, 0x1fdfe000u,
            0x1fdff100u, 0x9000u);
        nk_context_restore(rail, 0x1fdfe000u,
            0x68fff400u, 0x9000u);
        rac_scheduler_save(rail, 0x68fff400u, 0x9000u);
        /* Nested returns are excluded; the first transfer to e1a0 seals the
         * authority input and must be followed immediately by e1a0. */
        ns_dr_rac_rfi_committed(0x00f24524u, 0x500ef258u, 0x50001234u, 0);
        ns_dr_rac_rfi_committed(0x00f24524u, 0x500ef25cu, 0x50005678u, 0);
        ns_dr_rac_rfi_committed(0x00f24524u, 0x6806e1a0u, 0x6806e1a0u,
            0x8800u);
        hit(rail, 0x6806e1a0u, 0x8023010cu,
            0x68fff400u,
            !strcmp(argv[1], "nk-context-rfi-preload-mismatch") ?
                0x8804u : 0x8800u);
        const uint32_t loaded = !strcmp(argv[1], "nk-context-rfi-value-mismatch") ?
            0x8ffcu : 0x9000u;
        hit(rail, 0x6806e1a4u, 0x807f0710u, loaded,
            0x68fff400u);
        ns_dr_rac_rfi_committed(0x00f24524u, 0x6806e1a0u, 0x6806e1a0u, 0);
    } else if (!strcmp(argv[1], "nk-context-rfi-censored")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        context_save(NS_DR_STACK_ENGINE_JIT, 0x68fff400u, 0x9000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e198u, 0x3c800020u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e19cu, 0x408a0729u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e8c4u, 0x0fff0001u, 0x68fff400u);
        nk_context_save(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x1fdff100u, 0x9000u);
        nk_context_restore(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x68fff400u, 0x9000u);
        rac_scheduler_save(NS_DR_STACK_ENGINE_JIT, 0x68fff400u, 0x9000u);
        ns_dr_rac_rfi_committed(0x00f24524u, 0x6806e1a0u, 0x6806e1a0u, 0);
        nk_context_save(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x68fff400u, 0x9100u);
    } else if (!strcmp(argv[1], "nk-context-rfi-mismatch")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        context_save(NS_DR_STACK_ENGINE_JIT, 0x68fff400u, 0x9000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e198u, 0x3c800020u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e19cu, 0x408a0729u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e8c4u, 0x0fff0001u, 0x68fff400u);
        nk_context_save(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x1fdff100u, 0x9000u);
        nk_context_restore(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x68fff400u, 0x9000u);
        rac_scheduler_save(NS_DR_STACK_ENGINE_JIT, 0x68fff400u, 0x9000u);
        ns_dr_rac_rfi_committed(0x00f24524u, 0x6806e1a0u, 0x6806e1a0u, 0);
        ns_dr_rac_rfi_committed(0x00f24524u, 0x500ef258u, 0x6806e1a0u, 0);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e1a0u, 0x8023010cu,
            0x68fff400u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e1a4u, 0x807f0710u, 0x9000u,
            0x68fff400u);
    } else if (!strcmp(argv[1], "nk-context-rfi-first-mismatch")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        context_save(NS_DR_STACK_ENGINE_JIT, 0x68fff400u, 0x9000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e198u, 0x3c800020u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e19cu, 0x408a0729u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e8c4u, 0x0fff0001u, 0x68fff400u);
        nk_context_save(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x1fdff100u, 0x9000u);
        nk_context_restore(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x68fff400u, 0x9000u);
        rac_scheduler_save(NS_DR_STACK_ENGINE_JIT, 0x68fff400u, 0x9000u);
        ns_dr_rac_rfi_committed(0x00f24524u, 0x500ef258u, 0x6806e1a0u, 0);
        ns_dr_rac_rfi_committed(0x00f24524u, 0x6806e1a0u, 0x6806e1a0u, 0);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e1a0u, 0x8023010cu,
            0x68fff400u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e1a4u, 0x807f0710u, 0x9000u,
            0x68fff400u);
    } else if (!strcmp(argv[1], "nk-context-rfi-wrong-lr")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        context_save(NS_DR_STACK_ENGINE_JIT, 0x68fff400u, 0x9000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e198u, 0x3c800020u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e19cu, 0x408a0729u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e8c4u, 0x0fff0001u, 0x68fff400u);
        nk_context_save(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x1fdff100u, 0x9000u);
        nk_context_restore(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x68fff400u, 0x9000u);
        rac_scheduler_save(NS_DR_STACK_ENGINE_JIT, 0x68fff400u, 0x9000u);
        ns_dr_rac_rfi_committed(0x00f24524u, 0x6806e1a0u, 0x500ef258u, 0);
        ns_dr_rac_rfi_committed(0x00f24524u, 0x6806e1a0u, 0x6806e1a0u, 0);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e1a0u, 0x8023010cu,
            0x68fff400u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e1a4u, 0x807f0710u, 0x9000u,
            0x68fff400u);
    } else if (!strcmp(argv[1], "nk-context-all-rfi-inactive")) {
        ns_dr_rac_rfi_census_committed(0x00f24524u, 0x6806e1a0u,
            0x6806e1a0u, 0x8800u);
    } else if (!strcmp(argv[1], "nk-context-all-rfi-unsealed")) {
        rac_open_step5(NS_DR_STACK_ENGINE_JIT);
        ns_dr_rac_rfi_census_committed(0x00f24524u, 0x6806e1a0u,
            0x6806e1a0u, 0x8800u);
    } else if (!strcmp(argv[1], "nk-context-all-rfi-known")) {
        rac_open_step5(NS_DR_STACK_ENGINE_JIT);
        rac_scheduler_save(NS_DR_STACK_ENGINE_JIT, 0x68fff400u, 0x9000u);
        ns_dr_rac_rfi_census_committed(0x00f24524u, 0x6806e1a0u,
            0x6806e1a0u, 0x8800u);
        ns_dr_rac_rfi_census_committed(0x00f24524u, 0x6806e1a0u,
            0x6806e1a0u, 0x8810u);
        /* The evidence calls above must leave the established exact-source
         * authority path untouched. */
        ns_dr_rac_rfi_committed(0x00f24524u, 0x6806e1a0u,
            0x6806e1a0u, 0x8800u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e1a0u, 0x8023010cu,
            0x68fff400u, 0x8800u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e1a4u, 0x807f0710u,
            0x9000u, 0x68fff400u);
    } else if (!strcmp(argv[1], "nk-context-all-rfi-distinct")) {
        rac_open_step5(NS_DR_STACK_ENGINE_JIT);
        rac_scheduler_save(NS_DR_STACK_ENGINE_JIT, 0x68fff400u, 0x9000u);
        ns_dr_rac_rfi_census_committed(0x00f24600u, 0x6806e1a0u,
            0x6806e1a0u, 0x8810u);
    } else if (!strcmp(argv[1], "nk-context-all-rfi-overflow")) {
        rac_open_step5(NS_DR_STACK_ENGINE_JIT);
        rac_scheduler_save(NS_DR_STACK_ENGINE_JIT, 0x68fff400u, 0x9000u);
        for (unsigned i = 0; i < 9; ++i)
            ns_dr_rac_rfi_census_committed(0x00f24600u + i * 4u,
                0x50000000u + i * 4u, 0x6806e1a0u, 0x8800u + i * 4u);
    } else if (!strcmp(argv[1], "nk-context-scheduler-mixed-rails")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        context_save(NS_DR_STACK_ENGINE_JIT, 0x68fff400u, 0x9000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e198u, 0x3c800020u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e19cu, 0x408a0729u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e8c4u, 0x0fff0001u, 0x68fff400u);
        nk_context_save(NS_DR_STACK_ENGINE_INTERP, 0x1fdfe000u,
            0x1fdff100u, 0x9000u);
        nk_context_restore(NS_DR_STACK_ENGINE_INTERP, 0x1fdfe000u,
            0x68fff400u, 0x9000u);
        rac_scheduler_save(NS_DR_STACK_ENGINE_INTERP, 0x68fff400u, 0x9000u);
        ns_dr_rac_rfi_committed(0x00f24524u, 0x6806e1a0u,
            0x6806e1a0u, 0x8800u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e1a0u, 0x8023010cu,
            0x68fff400u, 0x8800u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e1a4u, 0x807f0710u,
            0x9000u, 0x68fff400u);
    } else if (!strcmp(argv[1], "nk-context-scheduler-retry")) {
        rac_open_step5(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x00f245a0u, 0x810e0004u, 0x1fdfe000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x00f245a0u, 0x810e0004u, 0x1fdfe000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x00f245a4u, 0x9106010cu,
            0x68fff400u, 0x9000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x00f245a4u, 0x9106010cu,
            0x68fff400u, 0x9000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x00f245a8u, 0x90460114u, 0x68fff400u);
    } else if (!strcmp(argv[1], "nk-context-scheduler-duplicate")) {
        rac_open_step5(NS_DR_STACK_ENGINE_JIT);
        rac_scheduler_save(NS_DR_STACK_ENGINE_JIT, 0x68fff400u, 0x9000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x00f245a0u, 0x810e0004u, 0x1fdfe000u);
        ns_dr_rac_rfi_committed(0x00f24524u, 0x6806e1a0u, 0x6806e1a0u, 0);
    } else if (!strcmp(argv[1], "nk-context-scheduler-intervening")) {
        rac_open_step5(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x00f245a0u, 0x810e0004u, 0x1fdfe000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e198u, 0x3c800020u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x00f245a4u, 0x9106010cu,
            0x68fff400u, 0x9000u);
    } else if (!strcmp(argv[1], "nk-context-scheduler-wrong")) {
        rac_open_step5(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x00f245a0u, 0x810e0004u, 0x1fdfe000u);
        hit(NS_DR_STACK_ENGINE_INTERP, 0x00f245a4u, 0x9106010cu,
            0x68fff400u, 0x9000u);
    } else if (!strcmp(argv[1], "nk-context-rfi-before-scheduler")) {
        rac_open_step5(NS_DR_STACK_ENGINE_JIT);
        ns_dr_rac_rfi_committed(0x00f24524u, 0x6806e1a0u, 0x6806e1a0u, 0);
        context_restore(NS_DR_STACK_ENGINE_JIT, 0x68fff400u, 0x9000u);
    } else if (!strcmp(argv[1], "nk-context-scoped-child-drift")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        context_save(NS_DR_STACK_ENGINE_JIT, 0x68fff400u, 0x9000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e198u, 0x3c800020u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e19cu, 0x408a0729u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e8c4u, 0x0fff0001u, 0x68fff400u);
        nk_context_save(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x1fdff100u, 0x9000u);
        nk_context_restore(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x68fff400u, 0x9000u);
        nk_context_save(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x68fff400u, 0x9100u);
        nk_context_restore(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x1fdff100u, 0x9000u);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        context_restore(NS_DR_STACK_ENGINE_JIT, 0x68fff400u, 0x9100u);
    } else if (!strcmp(argv[1], "nk-context-scoped-child-repeated")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        for (unsigned cycle = 0; cycle < 2; ++cycle) {
            const uint32_t old_value = 0x9000u + cycle * 0x100u;
            const uint32_t new_value = old_value + 0x100u;
            context_save(NS_DR_STACK_ENGINE_JIT, 0x68fff400u, old_value);
            hit(NS_DR_STACK_ENGINE_JIT, 0x6806e198u, 0x3c800020u);
            hit(NS_DR_STACK_ENGINE_JIT, 0x6806e19cu, 0x408a0729u);
            hit(NS_DR_STACK_ENGINE_JIT, 0x6806e8c4u, 0x0fff0001u,
                0x68fff400u);
            nk_context_save(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
                0x1fdff100u, old_value);
            nk_context_restore(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
                0x68fff400u, old_value);
            nk_context_save(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
                0x68fff400u, new_value);
            nk_context_restore(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
                0x1fdff100u, old_value);
            context_restore(NS_DR_STACK_ENGINE_JIT, 0x68fff400u, new_value);
        }
    } else if (!strcmp(argv[1], "nk-context-scoped-child-overlap")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        context_save(NS_DR_STACK_ENGINE_JIT, 0x68fff400u, 0x9000u);
        context_save(NS_DR_STACK_ENGINE_JIT, 0x68fff500u, 0x9000u);
        /* Even a syntactically complete later RAC sequence must not reuse the
         * rejected first child or promote the overlapping second receipt. */
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e198u, 0x3c800020u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e19cu, 0x408a0729u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e8c4u, 0x0fff0001u, 0x68fff500u);
        nk_context_save(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x1fdff100u, 0x9000u);
        nk_context_restore(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x68fff500u, 0x9000u);
        nk_context_save(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x68fff500u, 0x9100u);
        nk_context_restore(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x1fdff100u, 0x9000u);
        context_restore(NS_DR_STACK_ENGINE_JIT, 0x68fff500u, 0x9100u);
    } else if (!strcmp(argv[1], "nk-context-scoped-child-poison")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        context_save(NS_DR_STACK_ENGINE_JIT, 0x68fff400u, 0x9000u);
        context_save(NS_DR_STACK_ENGINE_JIT, 0x68fff500u, 0x9000u);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        context_restore(NS_DR_STACK_ENGINE_JIT, 0x68fff500u, 0x9004u);
    } else if (!strcmp(argv[1], "nk-context-scoped-active-poison")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        context_save(NS_DR_STACK_ENGINE_JIT, 0x68fff400u, 0x9000u);
        /* A malformed exact-family word invokes global authority loss while
         * the sole scoped child is still active at step 1. */
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e1a0u, 0x60000000u,
            0x68fff400u);
    } else if (!strcmp(argv[1], "nk-context-sites")) {
        const uint32_t sites[] = {0x00f12b68u,0x00f12b6cu,0x00f12b70u,
            0x00f12c38u,0x00f12c40u,0x00f12c44u};
        fprintf(stderr, "[NK-CONTEXT-SITES]");
        for (unsigned i = 0; i < 6; ++i)
            fprintf(stderr, " %d", ns_dr_stack_transition_is_site(sites[i]));
        fprintf(stderr, " neighbors=%d/%d blocks=%d/%d/%d speculative=%d/%d/%d/%d\n",
            ns_dr_stack_transition_is_site(0x00f12b64u),
            ns_dr_stack_transition_is_site(0x00f12c3cu),
            ns_dr_stack_transition_block_has_site(0x00f12b60u, 4),
            ns_dr_stack_transition_block_has_site(0x00f12000u, 8),
            ns_dr_stack_transition_block_has_site(0x68060000u, 4),
            ns_dr_stack_transition_is_site(0x00f12b4cu),
            ns_dr_stack_transition_is_site(0x00f12c1cu),
            ns_dr_stack_transition_is_site(0x00f244d8u),
            ns_dr_stack_transition_is_site(0x00f24524u));
    } else if (!strcmp(argv[1], "host-reentry-positive")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        uint64_t token = ns_dr_host_reentry_enter();
        int commit = ns_dr_host_reentry_commit_enter(token);
        int exit = ns_dr_host_reentry_exit(token, 1);
        fprintf(stderr, "[HOST-API] token=%u commit=%d exit=%d\n",
            token != 0, commit, exit);
    } else if (!strcmp(argv[1], "host-reentry-nested")) {
        reset_complete(NS_DR_STACK_ENGINE_INTERP);
        select_unknown_usp(NS_DR_STACK_ENGINE_INTERP);
        exception_entry(NS_DR_STACK_ENGINE_INTERP, NS_DR_STACK_ENGINE_INTERP,
            0x2000u, 0x50001234u, 0x50005678u);
        uint64_t outer = ns_dr_host_reentry_enter();
        int oc = ns_dr_host_reentry_commit_enter(outer);
        uint64_t inner = ns_dr_host_reentry_enter();
        int ic = ns_dr_host_reentry_commit_enter(inner);
        int ie = ns_dr_host_reentry_exit(inner, 1);
        int oe = ns_dr_host_reentry_exit(outer, 1);
        fprintf(stderr, "[HOST-API] outer=%d/%d inner=%d/%d exits=%d/%d\n",
            outer != 0, oc, inner != 0, ic, ie, oe);
    } else if (!strcmp(argv[1], "host-reentry-balanced-child")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        uint64_t token = ns_dr_host_reentry_enter();
        int commit = ns_dr_host_reentry_commit_enter(token);
        uint64_t child = ns_dr_host_reentry_enter();
        int child_commit = ns_dr_host_reentry_commit_enter(child);
        int child_exit = ns_dr_host_reentry_exit(child, 1);
        int exit = ns_dr_host_reentry_exit(token, 1);
		fprintf(stderr, "[HOST-API] token=%u commit=%d child=%u/%d/%d exit=%d\n",
		    token != 0, commit, child != 0, child_commit, child_exit, exit);
    } else if (!strcmp(argv[1], "host-reentry-stale")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        uint64_t token = ns_dr_host_reentry_enter();
        fprintf(stderr, "[HOST-API] stale=%d\n",
            ns_dr_host_reentry_commit_enter(token + 1));
    } else if (!strcmp(argv[1], "host-reentry-wrong-owner")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        uint64_t token = ns_dr_host_reentry_enter();
        int committed = ns_dr_host_reentry_commit_enter(token);
        generic_switch(NS_DR_STACK_ENGINE_JIT, 0x20u, 0x0000u);
        fprintf(stderr, "[HOST-API] commit=%d exit=%d\n", committed,
            ns_dr_host_reentry_exit(token, 1));
    } else if (!strcmp(argv[1], "host-reentry-no-authority")) {
        fprintf(stderr, "[HOST-API] token=%llu\n",
            (unsigned long long)ns_dr_host_reentry_enter());
    } else if (!strcmp(argv[1], "host-reentry-no-exec-return")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        uint64_t token = ns_dr_host_reentry_enter();
        int commit = ns_dr_host_reentry_commit_enter(token);
        fprintf(stderr, "[HOST-API] commit=%d exit=%d\n", commit,
            ns_dr_host_reentry_exit(token, 0));
    } else if (!strcmp(argv[1], "host-reentry-staged-shutdown")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        fprintf(stderr, "[HOST-API] staged=%u\n",
            ns_dr_host_reentry_enter() != 0);
    } else if (!strcmp(argv[1], "mixed-context-evidence-terminal")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e14cu, 0x9305003cu,
            0x50001234u, 0x68fff740u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e150u, 0x90050040u,
            0x2700u, 0x68fff740u);
        mixed_context_common_excursion(NS_DR_STACK_ENGINE_JIT,
            0x10000u, 0x9000u);
        mixed_context_terminal(NS_DR_STACK_ENGINE_JIT, 0x68fff740u);
    } else if (!strcmp(argv[1], "mixed-context-evidence-redispatch")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e14cu, 0x9305003cu,
            0x50001234u, 0x68fff740u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e150u, 0x90050040u,
            0x2700u, 0x68fff740u);
        mixed_context_common_excursion(NS_DR_STACK_ENGINE_JIT,
            0x10000u, 0x9000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e228u, 0x8305003cu,
            0x68fff740u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e22cu, 0x4fde9342u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e240u, 0x419e0061u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e244u, 0x38210100u, 0x9000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e25cu, 0x9305003cu,
            0x50001234u, 0x68fff740u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e260u, 0x90850040u,
            0x00200000u, 0x68fff740u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e274u, 0x4bfffee0u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e154u, 0x91050000u,
            0x2700u, 0x68fff740u);
        mixed_context_common_excursion(NS_DR_STACK_ENGINE_JIT,
            0x10000u, 0x9000u);
        mixed_context_terminal(NS_DR_STACK_ENGINE_JIT, 0x68fff740u);
    } else if (!strcmp(argv[1], "mixed-context-evidence-transferred")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e14cu, 0x9305003cu,
            0x50001234u, 0x68fff740u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e150u, 0x90050040u,
            0x2700u, 0x68fff740u);
        context_save(NS_DR_STACK_ENGINE_JIT, 0x10000u, 0x9000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e198u, 0x3c800020u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e19cu, 0x408a0729u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e8c4u, 0x0fff0001u);
        context_restore(NS_DR_STACK_ENGINE_JIT, 0x10000u, 0x9000u);
        generic_switch(NS_DR_STACK_ENGINE_JIT, 0x20u, 0);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e1f0u, 0x40960018u);
        mixed_context_terminal(NS_DR_STACK_ENGINE_JIT, 0x68fff740u);
    } else if (!strcmp(argv[1], "mixed-context-evidence-latched-join")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e14cu, 0x9305003cu,
            0x50001234u, 0x68fff740u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e150u, 0x90050040u,
            0x2700u, 0x68fff740u);
        context_save(NS_DR_STACK_ENGINE_JIT, 0x10000u, 0x9000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e198u, 0x3c800020u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e19cu, 0x408a0729u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e8c4u, 0x0fff0001u);
        context_restore(NS_DR_STACK_ENGINE_JIT, 0x10000u, 0x9000u);
        /* Supersede the reusable table row after the exact e1a4 join. */
        context_save(NS_DR_STACK_ENGINE_JIT, 0x10000u, 0x9100u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e1f0u, 0x40960018u);
        mixed_context_terminal(NS_DR_STACK_ENGINE_JIT, 0x68fff740u);
    } else if (!strcmp(argv[1], "mixed-context-evidence-untyped-exclusion")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e14cu, 0x9305003cu,
            0x50001234u, 0x68fff740u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e150u, 0x90050040u,
            0x2700u, 0x68fff740u);
        context_save(NS_DR_STACK_ENGINE_JIT, 0x10000u, 0x9000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e198u, 0x3c800020u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e19cu, 0x408a0729u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e8c4u, 0x0fff0001u);
        /* Poison the reusable row; the following restore is deliberately untyped. */
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e190u, 0x60000000u,
            0x10000u, 0x9000u);
        context_restore(NS_DR_STACK_ENGINE_JIT, 0x10000u, 0x9000u);
    } else if (!strcmp(argv[1], "mixed-context-evidence-cross-engine")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e14cu, 0x9305003cu,
            0x50001234u, 0x68fff740u);
        hit(NS_DR_STACK_ENGINE_INTERP, 0x6806e150u, 0x90050040u,
            0x2700u, 0x68fff740u);
    } else if (!strcmp(argv[1], "mixed-context-evidence-interleaved")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e14cu, 0x9305003cu,
            0x50001111u, 0x68fff740u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e150u, 0x90050040u,
            0x2700u, 0x68fff740u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e14cu, 0x9305003cu,
            0x50002222u, 0x68fff780u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e150u, 0x90050040u,
            0x2700u, 0x68fff780u);
        mixed_context_common_excursion(NS_DR_STACK_ENGINE_JIT,
            0x20000u, 0x9000u);
        mixed_context_terminal(NS_DR_STACK_ENGINE_JIT, 0x68fff780u);
        mixed_context_common_excursion(NS_DR_STACK_ENGINE_JIT,
            0x10000u, 0x9000u);
        mixed_context_terminal(NS_DR_STACK_ENGINE_JIT, 0x68fff740u);
    } else if (!strcmp(argv[1], "mixed-context-evidence-nested")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e14cu, 0x9305003cu,
            0x50001111u, 0x68fff740u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e150u, 0x90050040u,
            0x2700u, 0x68fff740u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e14cu, 0x9305003cu,
            0x50002222u, 0x68fff780u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e150u, 0x90050040u,
            0x2700u, 0x68fff780u);
        mixed_context_common_excursion(NS_DR_STACK_ENGINE_JIT,
            0x10000u, 0x9000u);
        mixed_context_terminal(NS_DR_STACK_ENGINE_JIT, 0x68fff780u);
        mixed_context_common_excursion(NS_DR_STACK_ENGINE_JIT,
            0x10000u, 0x9000u);
        mixed_context_terminal(NS_DR_STACK_ENGINE_JIT, 0x68fff740u);
    } else if (!strcmp(argv[1], "mixed-context-evidence-wrong-opcode")) {
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e14cu, 0x60000000u,
            0x50001234u, 0x68fff740u);
    } else if (!strcmp(argv[1], "mixed-context-evidence-wrong-order")) {
        hit(NS_DR_STACK_ENGINE_INTERP, 0x6806e25cu, 0x9305003cu,
            0x50001234u, 0x68fff740u);
        hit(NS_DR_STACK_ENGINE_INTERP, 0x6806e228u, 0x8305003cu,
            0x68fff740u);
    } else if (!strcmp(argv[1], "mixed-context-evidence-capacity")) {
        for (unsigned i = 0; i < 65; ++i)
            hit(NS_DR_STACK_ENGINE_JIT, 0x6806e14cu, 0x9305003cu,
                0x50000000u + i, 0x68000000u + i * 0x40u);
    } else if (!strcmp(argv[1], "usp-numeric-no-mint")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c6f4u, 0x909f0048u, 0xdeadbeefu);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c6f8u, 0x4ca80020u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c6fcu, 0x48000a18u);
    } else if (!strcmp(argv[1], "fixed")) {
        reset_complete(NS_DR_STACK_ENGINE_INTERP);
        generic_switch(NS_DR_STACK_ENGINE_INTERP, 0x20u, 0x3000u);
        const uint32_t pc[] = { 0x6806d29cu,0x6806d2a0u,
            0x6806d2a4u,0x6806d2a8u };
        const uint32_t op[] = { 0x903f0050u,0x57390734u,
            0x803f004cu,0x60c61000u };
        for (unsigned i = 0; i < 4; ++i)
            hit(NS_DR_STACK_ENGINE_INTERP, pc[i], op[i]);
    } else if (!strcmp(argv[1], "fixed-abandon")) {
        reset_complete(NS_DR_STACK_ENGINE_INTERP);
        generic_switch(NS_DR_STACK_ENGINE_INTERP, 0x20u, 0x0000u);
        hit(NS_DR_STACK_ENGINE_INTERP, 0x6806d7b0u, 0x903f0048u);
        hit(NS_DR_STACK_ENGINE_INTERP, 0x6806d7b4u, 0x803f004cu);
        hit(NS_DR_STACK_ENGINE_INTERP, 0x6806d114u, 0x48000000u);
    } else if (!strcmp(argv[1], "exception-jit") ||
               !strcmp(argv[1], "exception-interp")) {
        int engine = !strcmp(argv[1], "exception-jit") ?
            NS_DR_STACK_ENGINE_JIT : NS_DR_STACK_ENGINE_INTERP;
        reset_complete(engine);
        select_unknown_usp(engine);
        exception_entry(engine, engine, 0x2000u, 0x50001234u, 0x50005678u);
    } else if (!strcmp(argv[1], "exception-nested")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        generic_switch(NS_DR_STACK_ENGINE_JIT, 0x20u, 0x0000u);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x1f00u, 0x50005678u, 0x5000789au);
    } else if (!strcmp(argv[1], "exception-cross-engine")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_INTERP,
            0x2000u, 0x50001234u, 0x50005678u);
    } else if (!strcmp(argv[1], "exception-wrong-r1")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        const uint32_t pc[] = { 0x6806d7b0u,0x6806d7b4u,0x6806d7b8u,
            0x6806d7bcu,0x6806d7c0u,0x6806d7c8u,0x6806d7ccu };
        const uint32_t op[] = { 0x903f0048u,0x803f004cu,0x63390020u,
            0x4d6b5a42u,0x409b0008u,0x4d9f0021u,0xb481fff8u };
        for (unsigned i = 0; i < 7; ++i)
            hit(NS_DR_STACK_ENGINE_JIT, pc[i], op[i], 0,
                i == 6 ? 0x2000u : 0);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806d7d0u, 0x93010002u,
            0x50001234u, 0x1ffcu);
    } else if (!strcmp(argv[1], "exception-retry")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_bank_start(NS_DR_STACK_ENGINE_JIT, 0x2000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806d7ccu, 0xb481fff8u, 0x2700u, 0x2000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806d7d0u, 0x93010002u,
            0x50001234u, 0x1ff8u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806d7d0u, 0x93010002u,
            0x50001234u, 0x1ff8u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806d7d4u, 0x54c7053au, 0x18u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806d7d8u, 0x7f1c382eu, 0x1000u, 0x18u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806d7dcu, 0xb0c10006u, 0x18u, 0x1ff8u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806d7e0u, 0xab780000u, 0x50005678u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806d7e4u, 0x7f001120u, 0x50005678u);
    } else if (!strcmp(argv[1], "exception-saved-pc-replay")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_bank_start(NS_DR_STACK_ENGINE_JIT, 0x2000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806d7d0u, 0x93010002u,
            0x50001234u, 0x1ff8u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806d7d0u, 0x93010002u,
            0x50001236u, 0x1ff8u);
    } else if (!strcmp(argv[1], "exception-unbanked")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
		select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806d7ccu, 0xb481fff8u, 0, 0x2000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806d7d0u, 0x93010002u,
            0x50001234u, 0x1ff8u);
    } else if (!strcmp(argv[1], "exception-inherited") ||
               !strcmp(argv[1], "exception-inherited-cross-engine")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        inherited_exception_entry(NS_DR_STACK_ENGINE_JIT,
            !strcmp(argv[1], "exception-inherited-cross-engine") ?
                NS_DR_STACK_ENGINE_INTERP : NS_DR_STACK_ENGINE_JIT,
            0x1f00u, 0x50005678u, 0x5000789au);
    } else if (!strcmp(argv[1], "exception-inherited-retry")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806d7ccu, 0xb481fff8u, 0x2700u, 0x1f00u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806d7ccu, 0xb481fff8u, 0x2700u, 0x1f00u);
        inherited_exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x1f00u, 0x50005678u, 0x5000789au);
    } else if (!strcmp(argv[1], "exception-inherited-drift")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806d7ccu, 0xb481fff8u, 0x2700u, 0x1f00u);
        generic_switch(NS_DR_STACK_ENGINE_JIT, 0x20u, 0x3000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806d7d0u, 0x93010002u,
            0x50005678u, 0x1ef8u);
    } else if (!strcmp(argv[1], "exception-authority-repopulate")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x00f12b68u, 0x60000000u,
            0x1fdfe000u);
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x3000u, 0x5000789au, 0x50009abcu);
    } else if (!strcmp(argv[1], "authority-empty-repeated-invalidation")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x00f12b68u, 0x60000000u,
            0x1fdfe000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x00f12b68u, 0x60000000u,
            0x1fdfe000u);
    } else if (!strcmp(argv[1], "exception-inherited-suspended")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        nk_context_save(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x10000u, 0x9000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806d7ccu, 0xb481fff8u, 0x2700u, 0x2000u);
    } else if (!strcmp(argv[1], "exception-inherited-typed")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        nk_context_save(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x10000u, 0x9000u);
        nk_context_restore(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x10000u, 0x9000u);
        inherited_exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
    } else if (!strcmp(argv[1], "exception-inherited-unknown")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806d7ccu, 0xb481fff8u, 0x2700u, 0x2000u);
    } else if (!strcmp(argv[1], "exception-inherited-overlap")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806d7ccu, 0xb481fff8u, 0x2700u, 0x2000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806d7ccu, 0xb481fff8u, 0x2700u, 0x2100u);
    } else if (!strcmp(argv[1], "exception-inherited-rte")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        inherited_exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x1f00u, 0x50005678u, 0x5000789au);
        rte_route(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x1ef8u, 0x50005678u, false);
    } else if (!strcmp(argv[1], "exception-rte-vector58-jit") ||
               !strcmp(argv[1], "exception-rte-vector68-interp")) {
        const int engine = !strcmp(argv[1], "exception-rte-vector58-jit") ?
            NS_DR_STACK_ENGINE_JIT : NS_DR_STACK_ENGINE_INTERP;
        const uint32_t vector = engine == NS_DR_STACK_ENGINE_JIT ? 0x58u : 0x68u;
        const uint32_t saved_pc = engine == NS_DR_STACK_ENGINE_JIT ?
            0x101ead68u : 0x101ead78u;
        reset_complete(engine);
        select_unknown_usp(engine);
        exception_entry(engine, engine, 0x3000u, saved_pc,
            0x102c805eu, vector);
        rte_format0_route(engine, engine, 0x2ff8u, saved_pc);
    } else if (!strcmp(argv[1], "exception-shadow-deeper")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        inherited_exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x1f00u, 0x50005678u, 0x5000789au);
        rte_route(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x1ff8u, 0x50001234u, false);
    } else if (!strcmp(argv[1], "exception-shadow-fe01")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        fe01_return(NS_DR_STACK_ENGINE_JIT, 0x1ff8u, 0x50001234u);
    } else if (!strcmp(argv[1], "exception-shadow-target-mismatch")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        rte_route(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x1ff8u, 0x50009999u, false);
    } else if (!strcmp(argv[1], "exception-shadow-skip")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c6a4u, 0x80610002u, 0x1ff8u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c6b0u, 0x38210008u, 0x2000u);
    } else if (!strcmp(argv[1], "exception-shadow-overflow")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        for (unsigned i = 1; i < 257; ++i)
            inherited_exception_entry(NS_DR_STACK_ENGINE_JIT,
                NS_DR_STACK_ENGINE_JIT, 0x2000u - i * 0x10u,
                0x50001234u + i * 2u, 0x50005678u);
    } else if (!strcmp(argv[1], "exception-shadow-interleave")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        inherited_exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x1f00u, 0x50005678u, 0x5000789au);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c6a4u, 0x80610002u, 0x1ff8u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c6a4u, 0x80610002u, 0x1ef8u);
        rte_finish(NS_DR_STACK_ENGINE_JIT, 0x1ef8u, 0x50005678u);
        rte_finish(NS_DR_STACK_ENGINE_JIT, 0x1ff8u, 0x50001234u);
    } else if (!strcmp(argv[1], "exception-shadow-zero-key-bank")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        nk_context_save(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x10000u, 0x9000u);
        /* Fresh reset authority can enter a banked exception while RAC remains
         * suspended; the frame is typed by its bank claim but has no key. */
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        rte_route(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x1ff8u, 0x50001234u, false);
    } else if (!strcmp(argv[1], "exception-shadow-zero-key-foreign-bank")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        nk_context_save(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x10000u, 0x9000u);
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        generic_switch(NS_DR_STACK_ENGINE_JIT, 0x20u, 0x0000u);
        rte_route(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x1ff8u, 0x50001234u, false);
    } else if (!strcmp(argv[1], "exception-shadow-zero-key-foreign-generation")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        nk_context_save(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x10000u, 0x9000u);
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        /* Same ISP enum and owner producer, but a new reset generation/ref. */
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        rte_route(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x1ff8u, 0x50001234u, false);
    } else if (!strcmp(argv[1], "exception-shadow-rte-suspended-lineage") ||
               !strcmp(argv[1], "exception-shadow-rte-poisoned-lineage") ||
               !strcmp(argv[1], "exception-shadow-rte-replaced-lineage")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        nk_context_save(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x10000u, 0x9000u);
        nk_context_restore(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x10000u, 0x9000u);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        rte_tail_before_commit(NS_DR_STACK_ENGINE_JIT,
            0x1ff8u, 0x50001234u);
        if (!strcmp(argv[1], "exception-shadow-rte-poisoned-lineage")) {
            hit(NS_DR_STACK_ENGINE_JIT, 0x00f12b68u, 0x60000000u,
                0x1fdfe000u);
        } else {
            if (!strcmp(argv[1], "exception-shadow-rte-replaced-lineage"))
                reset_complete(NS_DR_STACK_ENGINE_JIT);
            nk_context_save(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
                0x10000u, 0x9004u);
        }
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c6bcu, 0x7c781b78u,
            0x50001234u);
    } else if (!strcmp(argv[1], "exception-shadow-rte-suspended-arm") ||
               !strcmp(argv[1], "exception-shadow-rte-suspended-arm-replaced") ||
               !strcmp(argv[1], "exception-shadow-rte-suspended-arm-revoked")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        nk_context_save(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x10000u, 0x9000u);
        nk_context_restore(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x10000u, 0x9000u);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        if (!strcmp(argv[1], "exception-shadow-rte-suspended-arm-replaced"))
            reset_complete(NS_DR_STACK_ENGINE_JIT);
        nk_context_save(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x10000u, 0x9004u);
        if (!strcmp(argv[1], "exception-shadow-rte-suspended-arm-revoked"))
            hit(NS_DR_STACK_ENGINE_JIT, 0x00f12b68u, 0x60000000u,
                0x1fdfe000u);
        rte_route(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x1ff8u, 0x50001234u, false);
    } else if (!strcmp(argv[1], "aline-retire-dfbe-jit")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x5000dfa0u);
        aline_continuation_slot(NS_DR_STACK_ENGINE_JIT,
            NS_DR_STACK_ENGINE_JIT, 0x1ff8u, 0x50001234u, false, true);
        aline_rts_retire(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x1ff8u, 0x50001236u);
    } else if (!strcmp(argv[1], "aline-retire-interleaved-foreign")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        nk_context_save(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x10000u, 0x9000u);
        nk_context_restore(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x10000u, 0x9000u);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001000u, 0x5000dfa0u);
        for (unsigned i = 1; i < 8; ++i)
            inherited_exception_entry(NS_DR_STACK_ENGINE_JIT,
                NS_DR_STACK_ENGINE_JIT, 0x2000u - i * 0x100u,
                0x50001000u + i * 2u, 0x5000dfa0u);
        nk_context_save(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x10000u, 0x8ff0u);
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x3000u, 0x50002000u, 0x5000dfa0u);
        nk_context_restore(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x10000u, 0x8ff0u);
        aline_continuation_slot(NS_DR_STACK_ENGINE_JIT,
            NS_DR_STACK_ENGINE_JIT, 0x18f8u, 0x5000100eu, false);
        aline_rts_retire(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x18f8u, 0x50001010u);
    } else if (!strcmp(argv[1], "aline-retire-replaced-bank")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x5000dfa0u);
        aline_continuation_slot(NS_DR_STACK_ENGINE_JIT,
            NS_DR_STACK_ENGINE_JIT, 0x1ff8u, 0x50001234u, false);
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        aline_rts_retire(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x1ff8u, 0x50001236u);
    } else if (!strcmp(argv[1], "aline-retire-suspended-frame")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        nk_context_save(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x10000u, 0x9000u);
        nk_context_restore(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x10000u, 0x9000u);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x5000dfa0u);
        nk_context_save(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x10000u, 0x8ff0u);
        aline_continuation_slot(NS_DR_STACK_ENGINE_JIT,
            NS_DR_STACK_ENGINE_JIT, 0x1ff8u, 0x50001234u, false);
        aline_rts_retire(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x1ff8u, 0x50001236u);
    } else if (!strcmp(argv[1], "aline-retire-context-drift")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        nk_context_save(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x10000u, 0x9000u);
        nk_context_restore(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x10000u, 0x9000u);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x5000dfa0u);
        aline_continuation_slot(NS_DR_STACK_ENGINE_JIT,
            NS_DR_STACK_ENGINE_JIT, 0x1ff8u, 0x50001234u, false);
        nk_context_restore(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x20000u, 0xa000u);
        aline_rts_retire(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x1ff8u, 0x50001236u);
    } else if (!strcmp(argv[1], "aline-slot-ambiguous-authority")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x5000dfa0u);
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x5000dfa0u);
        aline_continuation_slot(NS_DR_STACK_ENGINE_JIT,
            NS_DR_STACK_ENGINE_JIT, 0x1ff8u, 0x50001234u, false);
    } else if (!strcmp(argv[1], "aline-retire-dfde-interp")) {
        reset_complete(NS_DR_STACK_ENGINE_INTERP);
        select_unknown_usp(NS_DR_STACK_ENGINE_INTERP);
        exception_entry(NS_DR_STACK_ENGINE_INTERP, NS_DR_STACK_ENGINE_INTERP,
            0x2000u, 0x50005678u, 0x5000dfa0u);
        aline_continuation_slot(NS_DR_STACK_ENGINE_INTERP,
            NS_DR_STACK_ENGINE_INTERP, 0x1ff8u, 0x50005678u, true);
        aline_rts_retire(NS_DR_STACK_ENGINE_INTERP, NS_DR_STACK_ENGINE_INTERP,
            0x1ff8u, 0x5000567au);
    } else if (!strcmp(argv[1], "aline-retire-mixed")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x5000789au, 0x5000dfa0u);
        aline_continuation_slot(NS_DR_STACK_ENGINE_INTERP,
            NS_DR_STACK_ENGINE_JIT, 0x1ff8u, 0x5000789au, false);
        aline_rts_retire(NS_DR_STACK_ENGINE_INTERP, NS_DR_STACK_ENGINE_JIT,
            0x1ff8u, 0x5000789cu);
    } else if (!strcmp(argv[1], "aline-slot-wrong-source")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x5000dfa0u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680616ccu, 0xacd80002u, 0x5000dfc0u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680616d0u, 0x7c81d92eu,
            0x50009999u, 0x1ff0u, 0x0cu);
    } else if (!strcmp(argv[1], "aline-slot-wrong-base")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x5000dfa0u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680616ccu, 0xacd80002u, 0x5000dfc0u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680616d0u, 0x7c81d92eu,
            0x50001236u, 0x1fe8u, 0x0cu);
    } else if (!strcmp(argv[1], "aline-slot-wrong-displacement")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x5000dfa0u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680616ccu, 0xacd80002u, 0x5000dfc0u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680616d0u, 0x7c81d92eu,
            0x50001236u, 0x1ff0u, 0x14u);
    } else if (!strcmp(argv[1], "aline-slot-wrong-successor")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x5000dfa0u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680616ccu, 0xacd80002u, 0x5000dfc0u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680616d0u, 0x7c81d92eu,
            0x50001236u, 0x1ff0u, 0x0cu);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680616d4u, 0x60000000u);
    } else if (!strcmp(argv[1], "aline-slot-wrong-then-valid")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x5000dfa0u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680616ccu, 0xacd80002u, 0x5000dfc0u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680616d0u, 0x7c81d92eu,
            0x50001236u, 0x1ff0u, 0x0cu);
        /* A malformed successor permanently rejects this producer attempt. The
         * valid-looking suffix must not repair it into an authoritative receipt. */
        hit(NS_DR_STACK_ENGINE_JIT, 0x680616d4u, 0x60000000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680616d4u, 0x50dd1b78u);
        aline_rts_retire(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x1ff8u, 0x50001236u);
    } else if (!strcmp(argv[1], "aline-slot-invalid-engine")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x5000dfa0u);
        hit(99, 0x680616ccu, 0xacd80002u, 0x5000dfc0u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680616d0u, 0x7c81d92eu,
            0x50001236u, 0x1ff0u, 0x0cu);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680616d4u, 0x50dd1b78u);
        aline_rts_retire(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x1ff8u, 0x50001236u);
    } else if (!strcmp(argv[1], "aline-rts-malformed")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x5000dfa0u);
        aline_continuation_slot(NS_DR_STACK_ENGINE_JIT,
            NS_DR_STACK_ENGINE_JIT, 0x1ff8u, 0x50001234u, false);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680a73a8u, 0x83010000u, 0x1ffcu);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680a73acu, 0x4bfc09f4u,
            0x50009999u, 0x1ffcu);
    } else if (!strcmp(argv[1], "aline-reject-preserves-context-authority")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x5000dfa0u);
        aline_continuation_slot(NS_DR_STACK_ENGINE_JIT,
            NS_DR_STACK_ENGINE_JIT, 0x1ff8u, 0x50001234u, false);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680a73a8u, 0x83010000u, 0x1ffcu);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680a73acu, 0x4bfc09f4u,
            0x50009999u, 0x1ffcu);
        nk_context_save(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x1fdff100u, 0x9000u);
        nk_context_restore(NS_DR_STACK_ENGINE_JIT, 0x1fdfe000u,
            0x1fdff100u, 0x9000u);
    } else if (!strcmp(argv[1], "aline-rts-dfc6-ignored")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x5000dfa0u);
        aline_continuation_slot(NS_DR_STACK_ENGINE_JIT,
            NS_DR_STACK_ENGINE_JIT, 0x1ff8u, 0x50001234u, false);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680a73a8u, 0x83010000u, 0x1ff8u);
    } else if (!strcmp(argv[1], "aline-rts-deeper-ignored")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x5000dfa0u);
        aline_continuation_slot(NS_DR_STACK_ENGINE_JIT,
            NS_DR_STACK_ENGINE_JIT, 0x1ff8u, 0x50001234u, false);
        inherited_exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x1f00u, 0x50005678u, 0x5000789au);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680a73a8u, 0x83010000u, 0x1ffcu);
    } else if (!strcmp(argv[1], "aline-rtd-jit")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x5000dfa0u);
        aline_rtd_slot(NS_DR_STACK_ENGINE_JIT, 0x1ff8u, 0x50009998u);
        aline_rtd_route(NS_DR_STACK_ENGINE_JIT, 0x1ff8u, 0x50009998u);
    } else if (!strcmp(argv[1], "aline-rtd-mixed")) {
        reset_complete(NS_DR_STACK_ENGINE_INTERP);
        select_unknown_usp(NS_DR_STACK_ENGINE_INTERP);
        exception_entry(NS_DR_STACK_ENGINE_INTERP, NS_DR_STACK_ENGINE_INTERP,
            0x2000u, 0x50001234u, 0x5000dfa0u);
        aline_rtd_slot(NS_DR_STACK_ENGINE_JIT, 0x1ff8u, 0x50008888u);
        aline_rtd_route(NS_DR_STACK_ENGINE_INTERP, 0x1ff8u, 0x50008888u);
    } else if (!strcmp(argv[1], "aline-rtd-wrong-target")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x5000dfa0u);
        aline_rtd_slot(NS_DR_STACK_ENGINE_JIT, 0x1ff8u, 0x50009998u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680a73a0u, 0x83010000u, 0x1ff8u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680a73a4u, 0x4bfc0a3cu,
            0x50007776u, 0x1ff8u);
    } else if (!strcmp(argv[1], "aline-rtd-wrong-immediate")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x5000dfa0u);
        aline_rtd_slot(NS_DR_STACK_ENGINE_JIT, 0x1ff8u, 0x50009998u);
        aline_rtd_route(NS_DR_STACK_ENGINE_JIT, 0x1ff8u, 0x50009998u, 6u);
    } else if (!strcmp(argv[1], "rte-format0-jit") ||
               !strcmp(argv[1], "rte-format0-interp") ||
               !strcmp(argv[1], "rte-format0-mixed") ||
               !strcmp(argv[1], "rte-format0-retry") ||
               !strcmp(argv[1], "rte-format0-0e7d")) {
        const int arm = !strcmp(argv[1], "rte-format0-interp") ?
            NS_DR_STACK_ENGINE_INTERP : NS_DR_STACK_ENGINE_JIT;
        const int close = !strcmp(argv[1], "rte-format0-mixed") ?
            NS_DR_STACK_ENGINE_INTERP : arm;
        reset_complete(arm);
        select_unknown_usp(arm);
        exception_entry(arm, arm, 0x2000u, 0x50001234u, 0x50005678u);
        rte_format0_route(arm, close, 0x1ff8u, 0x50001234u,
            !strcmp(argv[1], "rte-format0-retry"),
            !strcmp(argv[1], "rte-format0-0e7d"));
    } else if (!strcmp(argv[1], "rte-format0-malformed")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c68cu, 0xa0810006u, 0x1ff8u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c694u, 0x5085b6bau,
            0x0000u, 0x68fff000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c6a4u, 0x80610002u, 0x1ff8u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c6a8u, 0x4e800021u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c6b0u, 0x38210008u, 0x1ff8u);
    } else if (!strcmp(argv[1], "rte-format0-nested")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x3000u, 0x50001111u, 0x50002222u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c68cu, 0xa0810006u, 0x2ff8u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c690u, 0x7fe5fb78u, 0x68fff000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c694u, 0x5085b6bau, 0, 0x68fff000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c698u, 0x80a50830u, 0x68fff000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c69cu, 0xa0810000u, 0x2ff8u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c6a0u, 0x7ca803a6u, 0x6806c6b0u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c6a4u, 0x80610002u, 0x2ff8u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c6a8u, 0x4e800021u);
        inherited_exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2f00u, 0x50003333u, 0x50004444u);
        rte_format0_route(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2ef8u, 0x50003333u);
        rte_format0_finish(NS_DR_STACK_ENGINE_JIT, 0x2ff8u, 0x50001111u);
    } else if (!strcmp(argv[1], "rte-retained-top")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        rte_route(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x1ff8u, 0x50001234u, false);
    } else if (!strcmp(argv[1], "rte-boundary-cross-engine")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        rte_route(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_INTERP,
            0x1ff8u, 0x50001234u, false);
    } else if (!strcmp(argv[1], "rte-boundary-retry")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        rte_tail_before_commit(NS_DR_STACK_ENGINE_JIT,
            0x1ff8u, 0x50001234u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c6b8u, 0xab630000u,
            0x50001234u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c6bcu, 0x7c781b78u,
            0x50001234u);
    } else if (!strcmp(argv[1], "rte-boundary-wrong-close-opcode")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        rte_tail_before_commit(NS_DR_STACK_ENGINE_JIT,
            0x1ff8u, 0x50001234u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c6bcu, 0x60000000u,
            0x50001234u);
    } else if (!strcmp(argv[1], "rte-retained-survives-cursor")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68065970u, 0x38350004u, 0x7000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68065974u, 0x4bffd9ecu);
        rte_route(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x1ff8u, 0x50001234u, false);
    } else if (!strcmp(argv[1], "rte-retained-loses-owner")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e1a0u, 0x8023010cu, 0x9000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806e1a4u, 0x807f0710u);
        rte_route(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_INTERP,
            0x1ff8u, 0x50001234u, false);
    } else if (!strcmp(argv[1], "rte-unretained")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        rte_route(NS_DR_STACK_ENGINE_INTERP, NS_DR_STACK_ENGINE_JIT,
            0x3000u, 0x50009999u, false);
    } else if (!strcmp(argv[1], "rte-direct-c6a4")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_INTERP, 0x6806c6a4u, 0x80610002u, 0x3000u);
        rte_finish(NS_DR_STACK_ENGINE_INTERP, 0x3000u, 0x50009999u);
    } else if (!strcmp(argv[1], "rte-target-mismatch")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        rte_route(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x1ff8u, 0x50001238u, false);
    } else if (!strcmp(argv[1], "rte-retained-non-top")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        generic_switch(NS_DR_STACK_ENGINE_JIT, 0x20u, 0x0000u);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x1f00u, 0x50005678u, 0x5000789au);
        rte_route(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x1ff8u, 0x50001234u, false);
    } else if (!strcmp(argv[1], "rte-overflow")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        for (unsigned i = 0; i < 9; ++i) {
            hit(NS_DR_STACK_ENGINE_JIT, 0x6806c6a0u, 0x7ca803a6u);
            hit(NS_DR_STACK_ENGINE_JIT, 0x6806c6a4u, 0x80610002u,
                0x3000u + i * 8u);
        }
    } else if (!strcmp(argv[1], "rte-unretained-survives-reject")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c6a0u, 0x7ca803a6u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c6a4u, 0x80610002u, 0x3000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806f908u, 0x38210001u, 0x1000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806f90cu, 0x7c2903a6u);
        rte_finish(NS_DR_STACK_ENGINE_JIT, 0x3000u, 0x50009999u);
    } else if (!strcmp(argv[1], "rte-retained-loses-epoch")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
            0x2000u, 0x50001234u, 0x50005678u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c6a0u, 0x7ca803a6u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c6a4u, 0x80610002u, 0x1ff8u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806f908u, 0x38210001u, 0x1000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806f90cu, 0x7c2903a6u);
        rte_finish(NS_DR_STACK_ENGINE_JIT, 0x1ff8u, 0x50001234u);
    } else if (!strcmp(argv[1], "rte-prelude-not-next")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c6a0u, 0x7ca803a6u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c490u, 0x4d9e0020u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c6a4u, 0x80610002u, 0x3000u);
    } else if (!strcmp(argv[1], "rte-nested-lifo")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c6a0u, 0x7ca803a6u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c6a4u, 0x80610002u, 0x3000u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c6a8u, 0x4e800021u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c6a0u, 0x7ca803a6u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c6a4u, 0x80610002u, 0x2f00u);
        rte_finish(NS_DR_STACK_ENGINE_JIT, 0x2f00u, 0x50002222u);
        rte_finish(NS_DR_STACK_ENGINE_JIT, 0x3000u, 0x50001111u);
    } else if (!strcmp(argv[1], "rte-pending")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c6a0u, 0x7ca803a6u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c6a4u, 0x80610002u, 0x3000u);
    } else if (!strcmp(argv[1], "movec-vbr")) {
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c81cu, 0x7cff312eu,
            0, 0x68fff000u, 0x54u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c820u, 0x4ca80020u);
    } else if (!strncmp(argv[1], "movec-selector-", 15)) {
        uint32_t selector = strtoul(argv[1] + 15, NULL, 16);
        if (selector == 0x60u) reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_INTERP, 0x6806c81cu, 0x7cff312eu,
            0, 0x68fff000u, selector);
        hit(NS_DR_STACK_ENGINE_INTERP, 0x6806c820u, 0x4ca80020u);
    } else if (!strcmp(argv[1], "movec-abandon")) {
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c81cu, 0x7cff312eu,
            0, 0x68fff000u, 0x54u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806d114u, 0x48000000u);
    } else if (!strcmp(argv[1], "movec-wrong-opcode")) {
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c81cu, 0x7cff312eu,
            0, 0x68fff000u, 0x54u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c820u, 0x60000000u);
    } else if (!strcmp(argv[1], "movec-successor-alone")) {
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c820u, 0x4ca80020u);
    } else if (!strcmp(argv[1], "movec-identity-loss")) {
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c81cu, 0x7cff312eu,
            0, 0x68fff000u, 0x54u);
        exact_identity = false;
        hit(NS_DR_STACK_ENGINE_JIT, 0x6806c820u, 0x4ca80020u);
    } else if (!strcmp(argv[1], "ordinary-matrix")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        const int push_engine[] = { NS_DR_STACK_ENGINE_JIT,
            NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_INTERP,
            NS_DR_STACK_ENGINE_INTERP };
        const int pop_engine[] = { NS_DR_STACK_ENGINE_JIT,
            NS_DR_STACK_ENGINE_INTERP, NS_DR_STACK_ENGINE_JIT,
            NS_DR_STACK_ENGINE_INTERP };
        for (unsigned i = 0; i < 4; ++i) {
            uint32_t cell = 0x1000u + i * 0x100u;
            hit(push_engine[i], 0x68067d24u, 0x9701fffcu, 0x1234u, cell + 4u);
            hit(push_engine[i], 0x68067d28u, 0x537d1b78u);
            rts_complete(pop_engine[i], push_engine[i], cell,
                         0xdead0000u + i, 0xbeef0000u + i);
        }
    } else if (!strcmp(argv[1], "ordinary-aline")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68069560u, 0x9481fffcu, 0x9999u, 0x2004u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68069564u, 0x4ca80020u);
        rts_complete(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
                     0x2000u, 0xdeadu, 0xbeefu);
    } else if (!strcmp(argv[1], "ordinary-pre-reset")) {
        hit(NS_DR_STACK_ENGINE_INTERP, 0x68067d24u, 0x9701fffcu, 0x1234u, 0x3004u);
        hit(NS_DR_STACK_ENGINE_INTERP, 0x68067d28u, 0x537d1b78u);
        hit(NS_DR_STACK_ENGINE_INTERP, 0x680a73a8u, 0x83010000u, 0x3000u);
    } else if (!strcmp(argv[1], "ordinary-invalidation")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d24u, 0x9701fffcu, 0x1234u, 0x4004u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d28u, 0x537d1b78u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d74u, 0x60000000u, 0x1234u, 0x5004u);
        hit(NS_DR_STACK_ENGINE_INTERP, 0x680a73a8u, 0x83010000u, 0x4000u);
    } else if (!strcmp(argv[1], "ordinary-deeper")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d24u, 0x9701fffcu, 0x1111u, 0x5004u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d28u, 0x537d1b78u);
        hit(NS_DR_STACK_ENGINE_INTERP, 0x68067d74u, 0x9701fffcu, 0x2222u, 0x4ffcu);
        hit(NS_DR_STACK_ENGINE_INTERP, 0x68067d78u, 0x7f78daeeu);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067e88u, 0x9701fffcu, 0x3333u, 0x4ff4u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067e8cu, 0x3b030002u);
        rts_complete(NS_DR_STACK_ENGINE_INTERP, NS_DR_STACK_ENGINE_JIT,
                     0x5000u, 0xdeadu, 0x1111u);
    } else if (!strcmp(argv[1], "ordinary-unmatched-outstanding")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_INTERP, 0x68067e54u, 0x9701fffcu, 0x4444u, 0x7004u);
        hit(NS_DR_STACK_ENGINE_INTERP, 0x68067e58u, 0xab640002u);
        rts_complete(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_INTERP,
                     0x7100u, 0xdeadu, 0x7777u);
    } else if (!strcmp(argv[1], "ordinary-receipt-overflow")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        for (unsigned i = 0; i < 33; ++i)
            rts_complete(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
                         0x8000u + i * 4u, 0xdeadu, 0xbeefu);
    } else if (!strcmp(argv[1], "ordinary-successor-r1")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d24u, 0x9701fffcu, 0x1111u, 0x9004u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d28u, 0x537d1b78u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680a73a8u, 0x83010000u, 0x9000u, 0xdeadu);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680a73acu, 0x4bfc09f4u, 0xbeefu, 0x9004u);
    } else if (!strcmp(argv[1], "ordinary-successor-opcode")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680a73a8u, 0x83010000u, 0x9000u, 0xdeadu);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680a73acu, 0x60000000u, 0xbeefu, 0x9000u);
    } else if (!strcmp(argv[1], "ordinary-successor-orphan")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680a73acu, 0x4bfc09f4u, 0xbeefu, 0x9000u);
    } else if (!strcmp(argv[1], "ordinary-successor-intervening")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680a73a8u, 0x83010000u, 0x9000u, 0xdeadu);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d24u, 0x9701fffcu, 0x1111u, 0x9004u);
    } else if (!strcmp(argv[1], "ordinary-successor-pending")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680a73a8u, 0x83010000u, 0x9000u, 0xdeadu);
    } else if (!strcmp(argv[1], "ordinary-rotation")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d24u, 0x9701fffcu, 0x1234u, 0x6004u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d28u, 0x537d1b78u);
        reset_complete(NS_DR_STACK_ENGINE_INTERP);
        rts_complete(NS_DR_STACK_ENGINE_INTERP, NS_DR_STACK_ENGINE_JIT,
                     0x6000u, 0xdeadu, 0xbeefu);
    } else if (!strcmp(argv[1], "target-false-consumption")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_INTERP, 0x68067d74u, 0x9701fffcu,
            0x5000011eu, 0xa004u);
        hit(NS_DR_STACK_ENGINE_INTERP, 0x68067d78u, 0x7f78daeeu);
        rts_complete(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_INTERP,
                     0xa000u, 0xdeadu, 0x50000222u);
        relocation_chain(NS_DR_STACK_ENGINE_INTERP, 0x00100000u);
        rts_complete(NS_DR_STACK_ENGINE_INTERP, NS_DR_STACK_ENGINE_JIT,
                     0xa000u, 0xdeadu, 0x5000011eu);
    } else if (!strcmp(argv[1], "target-match")) {
        reset_complete(NS_DR_STACK_ENGINE_INTERP);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d74u, 0x9701fffcu,
            0x5000011eu, 0xb004u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d78u, 0x7f78daeeu);
        relocation_chain(NS_DR_STACK_ENGINE_JIT, 0x00100000u);
        rts_complete(NS_DR_STACK_ENGINE_INTERP, NS_DR_STACK_ENGINE_JIT,
                     0xb000u, 0xdeadu, 0x5000011eu);
    } else if (!strcmp(argv[1], "target-nontarget")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d74u, 0x9701fffcu,
            0x50000120u, 0xc004u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d78u, 0x7f78daeeu);
        rts_complete(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
                     0xc000u, 0xdeadu, 0x50000120u);
    } else if (!strncmp(argv[1], "relocation-matrix-", 18)) {
        unsigned pair = strtoul(argv[1] + 18, NULL, 10);
        int arm = ((pair >> 1) & 1) ? NS_DR_STACK_ENGINE_INTERP
                                    : NS_DR_STACK_ENGINE_JIT;
        int close = (pair & 1) ? NS_DR_STACK_ENGINE_INTERP
                               : NS_DR_STACK_ENGINE_JIT;
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(arm, 0x68067d74u, 0x9701fffcu, 0x5000011eu, 0x2604u);
        hit(arm, 0x68067d78u, 0x7f78daeeu);
        relocation_chain(close, pair == 3 ? 0x10000000u : 0x00100000u);
        rts_complete(close, close, 0x101827fcu, 0xdeadu, 0x5000011eu);
    } else if (!strcmp(argv[1], "boundary-unknown-bank")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d74u, 0x9701fffcu,
            0x5000011eu, 0x2604u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d78u, 0x7f78daeeu);
    } else if (!strcmp(argv[1], "boundary-wrong-successor")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d74u, 0x9701fffcu,
            0x5000011eu, 0x2604u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067e28u, 0x9701fffcu,
            0x50000222u, 0x2504u);
    } else if (!strcmp(argv[1], "boundary-epoch-loss")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d74u, 0x9701fffcu,
            0x5000011eu, 0x2604u);
        reset_complete(NS_DR_STACK_ENGINE_JIT);
    } else if (!strcmp(argv[1], "boundary-retry")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d74u, 0x9701fffcu,
            0x5000011eu, 0x2604u);
        hit(NS_DR_STACK_ENGINE_INTERP, 0x68067d74u, 0x9701fffcu,
            0x5000011eu, 0x2604u);
        hit(NS_DR_STACK_ENGINE_INTERP, 0x68067d78u, 0x7f78daeeu);
        relocation_chain(NS_DR_STACK_ENGINE_JIT, 0x00100000u);
        hit(NS_DR_STACK_ENGINE_INTERP, 0x680a73a8u, 0x83010000u,
            0x101827fcu, 0xdeadu);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680a73a8u, 0x83010000u,
            0x101827fcu, 0xdeadu);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680a73acu, 0x4bfc09f4u,
            0x5000011eu, 0x101827fcu);
    } else if (!strncmp(argv[1], "activation-matrix-", 18)) {
        unsigned pair = strtoul(argv[1] + 18, NULL, 10);
        int call_engine = ((pair >> 1) & 1) ? NS_DR_STACK_ENGINE_INTERP
                                             : NS_DR_STACK_ENGINE_JIT;
        int return_engine = (pair & 1) ? NS_DR_STACK_ENGINE_INTERP
                                        : NS_DR_STACK_ENGINE_JIT;
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
                        0x3000u, 0x50001234u, 0x50005678u);
        inner_jsr_call(call_engine, call_engine, 0x2804u);
        a6_link(call_engine, 0x2900u, 0x2800u);
        activation_return(return_engine, 0x27fcu);
    } else if (!strcmp(argv[1], "activation-wrong-continuation")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
                        0x3000u, 0x50001234u, 0x50005678u);
        inner_jsr_call(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT, 0x2804u);
        a6_link(NS_DR_STACK_ENGINE_JIT, 0x2900u, 0x2800u);
        activation_return(NS_DR_STACK_ENGINE_JIT, 0x27fcu, 0x50008b34u);
    } else if (!strcmp(argv[1], "activation-no-revive")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
                        0x3000u, 0x50001234u, 0x50005678u);
        inner_jsr_call(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT, 0x2804u);
        a6_link(NS_DR_STACK_ENGINE_JIT, 0x2900u, 0x2800u);
        activation_return(NS_DR_STACK_ENGINE_JIT, 0x27fcu, 0x50008b34u);
        activation_return(NS_DR_STACK_ENGINE_JIT, 0x27fcu);
    } else if (!strcmp(argv[1], "activation-retries")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
                        0x3000u, 0x50001234u, 0x50005678u);
        inner_jsr_call(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT, 0x2804u);
        a6_link(NS_DR_STACK_ENGINE_JIT, 0x2900u, 0x2800u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68068854u, 0x80760000u, 0x27fcu);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68068858u, 0x419a0064u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680688bcu, 0x83160004u, 0x27fcu);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680688bcu, 0x83160004u, 0x27fcu);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680688c0u, 0x38360008u,
            0x27fcu, 0x50008b32u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680688c4u, 0xab780000u,
            0x50008b32u, 0x2804u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680688c4u, 0xab780000u,
            0x50008b32u, 0x2804u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680688c8u, 0x531da2d6u, 0x50008b32u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680688ccu, 0x537d1b78u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680688d0u, 0x7fa803a6u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680688d4u, 0xaf780002u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680688d4u, 0xaf780002u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680688d8u, 0x7c761b78u, 0x2900u);
    } else if (!strcmp(argv[1], "activation-orphan")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680688bcu, 0x83160004u, 0x27fcu);
    } else if (!strcmp(argv[1], "activation-alias-only")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        a6_link(NS_DR_STACK_ENGINE_JIT, 0x2900u, 0x2800u);
        activation_return(NS_DR_STACK_ENGINE_JIT, 0x27fcu);
    } else if (!strncmp(argv[1], "activation-owner-evidence-", 26)) {
        unsigned pair = strtoul(argv[1] + 26, NULL, 10);
        int producer = ((pair >> 1) & 1) ? NS_DR_STACK_ENGINE_INTERP
                                         : NS_DR_STACK_ENGINE_JIT;
        int consumer = (pair & 1) ? NS_DR_STACK_ENGINE_INTERP
                                  : NS_DR_STACK_ENGINE_JIT;
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        evidence_jsr_call(producer, consumer, 0x50012340u,
                          0x50092060u, 0x2804u);
        a6_link(consumer, 0x2900u, 0x2800u);
        activation_return(consumer, 0x27fcu, 0x50012342u);
    } else if (!strcmp(argv[1], "activation-owner-broken-jsr")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067e0cu, 0x3b180002u, 0x50012340u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067e10u, 0xab630000u, 0x50092060u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067e14u, 0x507da2d7u, 0x50092060u);
    } else if (!strcmp(argv[1], "activation-owner-aggregate")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        for (unsigned i = 0; i < 80; ++i) {
            uint32_t pre_r1 = 0x4004u + i * 0x10u;
            evidence_jsr_call(NS_DR_STACK_ENGINE_JIT,
                              NS_DR_STACK_ENGINE_INTERP,
                              0x50012340u, 0x50092060u, pre_r1);
            a6_link(NS_DR_STACK_ENGINE_INTERP, 0x6000u + i * 4u,
                    pre_r1 - 4u);
            activation_return(NS_DR_STACK_ENGINE_INTERP, pre_r1 - 8u,
                              0x50012342u);
        }
    } else if (!strncmp(argv[1], "activation-owner-pc-jsr-matrix-", 31)) {
        unsigned pair = strtoul(argv[1] + 31, NULL, 10);
        int producer = ((pair >> 1) & 1) ? NS_DR_STACK_ENGINE_INTERP
                                         : NS_DR_STACK_ENGINE_JIT;
        int consumer = (pair & 1) ? NS_DR_STACK_ENGINE_INTERP
                                  : NS_DR_STACK_ENGINE_JIT;
        uint32_t cursor = (pair & 4u) ? 0x50042a2cu : 0x5004219eu;
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
                        0x3000u, 0x50001234u, 0x50005678u);
        evidence_pc_relative_jsr_call(producer, producer, cursor, 0x2804u);
        a6_link(consumer, 0x2900u, 0x2800u);
        activation_return(consumer, 0x27fcu, cursor + 2u);
    } else if (!strcmp(argv[1], "activation-owner-pc-jsr-all-interp")) {
        reset_complete(NS_DR_STACK_ENGINE_INTERP);
        select_unknown_usp(NS_DR_STACK_ENGINE_INTERP);
        exception_entry(NS_DR_STACK_ENGINE_INTERP,
                        NS_DR_STACK_ENGINE_INTERP,
                        0x3000u, 0x50001234u, 0x50005678u);
        evidence_pc_relative_jsr_call(NS_DR_STACK_ENGINE_INTERP,
                                      NS_DR_STACK_ENGINE_INTERP,
                                      0x5004219eu, 0x2804u);
        a6_link(NS_DR_STACK_ENGINE_INTERP, 0x2900u, 0x2800u);
        activation_return(NS_DR_STACK_ENGINE_INTERP, 0x27fcu, 0x500421a0u);
    } else if (!strcmp(argv[1], "activation-owner-pc-jsr-malformed")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d70u, 0x3b180003u, 0x5004219eu);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d74u, 0x9701fffcu,
            0x500421a0u, 0x2804u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d78u, 0x7f78daeeu);
        a6_link(NS_DR_STACK_ENGINE_JIT, 0x2900u, 0x2800u);
        activation_return(NS_DR_STACK_ENGINE_JIT, 0x27fcu, 0x500421a0u);
    } else if (!strcmp(argv[1], "activation-owner-pc-jsr-no-producer")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d74u, 0x9701fffcu,
            0x500421a0u, 0x2804u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d78u, 0x7f78daeeu);
        a6_link(NS_DR_STACK_ENGINE_JIT, 0x2900u, 0x2800u);
        activation_return(NS_DR_STACK_ENGINE_JIT, 0x27fcu, 0x500421a0u);
    } else if (!strcmp(argv[1], "activation-owner-pc-jsr-hook")) {
        int a = -2, b = -2, c = -2;
        int exact = ns_dr_stack_transition_operands(
            0x68067d70u, 0x3b180002u, &a, &b, &c);
        fprintf(stderr, "[PC-RELATIVE-JSR-EVIDENCE-HOOK] site=%d exact=%d operands=%d/%d/%d\n",
            ns_dr_stack_transition_is_site(0x68067d70u), exact, a, b, c);
    } else if (!strcmp(argv[1], "activation-owner-pc-jsr-alternate")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d70u, 0x3b180002u, 0x50040000u);
    } else if (!strcmp(argv[1], "activation-owner-pc-jsr-known-root")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        evidence_pc_relative_jsr_call(NS_DR_STACK_ENGINE_JIT,
                                      NS_DR_STACK_ENGINE_JIT,
                                      0x5004219eu, 0x2804u);
        a6_link(NS_DR_STACK_ENGINE_JIT, 0x2900u, 0x2800u);
        activation_return(NS_DR_STACK_ENGINE_JIT, 0x27fcu, 0x500421a0u);
    } else if (!strcmp(argv[1], "activation-owner-pc-jsr-wrong-continuation")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
                        0x3000u, 0x50001234u, 0x50005678u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d70u, 0x3b180002u, 0x5004219eu);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d74u, 0x9701fffcu,
            0x500421a2u, 0x2804u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d78u, 0x7f78daeeu);
    } else if (!strcmp(argv[1], "activation-owner-pc-jsr-engine-loss")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
                        0x3000u, 0x50001234u, 0x50005678u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d70u, 0x3b180002u, 0x5004219eu);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d74u, 0x9701fffcu,
            0x500421a0u, 0x2804u);
        hit(NS_DR_STACK_ENGINE_INTERP, 0x68067d78u, 0x7f78daeeu);
    } else if (!strcmp(argv[1], "activation-owner-pc-jsr-incomplete")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
                        0x3000u, 0x50001234u, 0x50005678u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d70u, 0x3b180002u, 0x5004219eu);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d74u, 0x9701fffcu,
            0x500421a0u, 0x2804u);
    } else if (!strcmp(argv[1], "activation-owner-pc-jsr-stale-epoch")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        exception_entry(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
                        0x3000u, 0x50001234u, 0x50005678u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d24u, 0x9701fffdu,
            0x1111u, 0x2904u);
        evidence_pc_relative_jsr_call(NS_DR_STACK_ENGINE_JIT,
                                      NS_DR_STACK_ENGINE_JIT,
                                      0x5004219eu, 0x2804u);
    } else if (!strncmp(argv[1], "ordinary-jsr-matrix-", 20)) {
        unsigned pair = strtoul(argv[1] + 20, NULL, 10);
        int producer = ((pair >> 1) & 1) ? NS_DR_STACK_ENGINE_INTERP
                                         : NS_DR_STACK_ENGINE_JIT;
        int commit = (pair & 1) ? NS_DR_STACK_ENGINE_INTERP
                                : NS_DR_STACK_ENGINE_JIT;
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        ordinary_jsr_call(producer, commit, 0x101eacd0u, 0x2804u);
        rts_complete(commit, producer, 0x2800u, 0xdeadu, 0x50066594u);
    } else if (!strcmp(argv[1], "ordinary-jsr-wrong-target")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067e0cu, 0x3b180002u, 0x50066592u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067e10u, 0xab630000u, 0x101eacd0u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067e14u, 0x507da2d6u, 0x101eacd0u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067e18u, 0x537d1b78u, 0x1234u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067e1cu, 0x7ee903a6u, 0x5678u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067e20u, 0x7fa803a6u, 0x9abcu);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067e24u, 0xab630002u, 0x101eace0u);
    } else if (!strcmp(argv[1], "ordinary-jsr-wrong-continuation")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067e0cu, 0x3b180002u, 0x50066592u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067e10u, 0xab630000u, 0x101eacd0u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067e14u, 0x507da2d6u, 0x101eacd0u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067e18u, 0x537d1b78u, 0x1234u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067e1cu, 0x7ee903a6u, 0x5678u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067e20u, 0x7fa803a6u, 0x9abcu);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067e24u, 0xab630002u, 0x101eacd0u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067e28u, 0x9701fffcu,
            0x50066596u, 0x2804u);
    } else if (!strcmp(argv[1], "ordinary-jsr-wrong-successor")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        ordinary_jsr_call(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
                          0x101eacd0u, 0x2804u);
        ordinary_jsr_call(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
                          0x101eace0u, 0x27fcu);
        /* Returning the older authoritative cell while a child is live must
           fail the boundary LIFO instead of censoring and popping the child. */
        rts_complete(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
                     0x2800u, 0xdeadu, 0x50066594u);
    } else if (!strcmp(argv[1], "ordinary-jsr-unknown-bank")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        select_unknown_usp(NS_DR_STACK_ENGINE_JIT);
        ordinary_jsr_call(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_JIT,
                          0x101eacd0u, 0x2804u);
    } else if (!strcmp(argv[1], "ordinary-jsr-pending")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067e0cu, 0x3b180002u, 0x50066592u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067e10u, 0xab630000u, 0x101eacd0u);
    } else if (!strcmp(argv[1], "base-wrong-opcode")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d74u, 0x9701fffcu,
            0x5000011eu, 0x2604u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d78u, 0x7f78daeeu);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68097170u, 0x60000000u,
            0x00100000u, 4u);
    } else if (!strcmp(argv[1], "base-wrong-value")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d74u, 0x9701fffcu,
            0x5000011eu, 0x2604u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d78u, 0x7f78daeeu);
        base_selection_chain(NS_DR_STACK_ENGINE_JIT, 0x00100000u);
    } else if (!strcmp(argv[1], "base-missing-successor")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d74u, 0x9701fffcu,
            0x5000011eu, 0x2604u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d78u, 0x7f78daeeu);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68097170u, 0x7c96d82eu,
            0x00100000u, 4u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68060fc0u, 0xaf780002u,
            0x50000626u);
    } else if (!strcmp(argv[1], "base-wrong-order")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d74u, 0x9701fffcu,
            0x5000011eu, 0x2604u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d78u, 0x7f78daeeu);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68097174u, 0x4bfc9e4cu,
            0x10000000u);
    } else if (!strcmp(argv[1], "base-pending")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d74u, 0x9701fffcu,
            0x5000011eu, 0x2604u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d78u, 0x7f78daeeu);
    } else if (!strcmp(argv[1], "base-epoch-loss")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d74u, 0x9701fffcu,
            0x5000011eu, 0x2604u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d78u, 0x7f78daeeu);
        reset_complete(NS_DR_STACK_ENGINE_INTERP);
    } else if (!strcmp(argv[1], "base-alternate-branch")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d74u, 0x9701fffcu,
            0x5000011eu, 0x2604u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d78u, 0x7f78daeeu);
        const uint32_t pc[] = {0x68097170u,0x68097174u,0x68060fc0u,
            0x68060fc4u,0x68060fc8u,0x68086438u,0x6808643cu,
            0x68066440u,0x68066444u,0x68066448u,0x6806644cu,
            0x68066450u,0x68066454u,0x68066458u,0x6806645cu,
            0x680b2060u,0x680b2064u};
        const uint32_t op[] = {0x7c96d82eu,0x4bfc9e4cu,0xaf780002u,
            0x7de40415u,0x537d1b78u,0x7de47b78u,0x4bfe0004u,
            0xaf780004u,0x80d8fffcu,0x537d1b78u,0x7fa803a6u,
            0x7c862411u,0xaf780002u,0x7c862014u,0x4ca80020u,
            0x3878000cu,0x4bfb5e80u};
        for (unsigned i = 0; i < 17; ++i) {
            uint32_t a = 0, b = 0;
            if (i == 0) b = 4u;
            if (i == 1 || i == 3 || i == 4 || i == 6) a = 0x10000000u;
            if (i == 5) b = 0x10000000u;
            if (i == 11) a = 0x00200000u;
            if (i == 16) a = 0x5000063eu;
            hit(NS_DR_STACK_ENGINE_JIT, pc[i], op[i], a, b);
        }
        hit(NS_DR_STACK_ENGINE_JIT, 0x68060fa4u, 0x8098fffcu, 0x50000646u);
    } else if (!strcmp(argv[1], "relocation-wrong-destination")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d74u, 0x9701fffcu,
            0x5000011eu, 0x2604u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d78u, 0x7f78daeeu);
        relocation_chain(NS_DR_STACK_ENGINE_JIT, 0x00100000u, 0x101827f8u);
    } else if (!strcmp(argv[1], "relocation-alias-conflict")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d74u, 0x9701fffcu,
            0x5000011eu, 0x2604u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d78u, 0x7f78daeeu);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d24u, 0x9701fffcu,
            0x50000222u, 0x10182800u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d28u, 0x537d1b78u);
        relocation_chain(NS_DR_STACK_ENGINE_JIT, 0x00100000u);
    } else if (!strcmp(argv[1], "relocation-wrong-returned")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d74u, 0x9701fffcu,
            0x5000011eu, 0x2604u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d78u, 0x7f78daeeu);
        relocation_chain(NS_DR_STACK_ENGINE_JIT, 0x00100000u);
        rts_complete(NS_DR_STACK_ENGINE_JIT, NS_DR_STACK_ENGINE_INTERP,
                     0x101827fcu, 0xdeadu, 0x50000120u);
    } else if (!strcmp(argv[1], "relocation-epoch-loss")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d74u, 0x9701fffcu,
            0x5000011eu, 0x2604u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d78u, 0x7f78daeeu);
        reset_complete(NS_DR_STACK_ENGINE_JIT);
    } else if (!strcmp(argv[1], "relocation-wrong-order")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d74u, 0x9701fffcu,
            0x5000011eu, 0x2604u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d78u, 0x7f78daeeu);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680633ccu, 0x7c812378u, 0x2800u);
    } else if (!strcmp(argv[1], "relocation-missing-successor")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d74u, 0x9701fffcu,
            0x5000011eu, 0x2604u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d78u, 0x7f78daeeu);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680972f8u, 0x80210000u, 0x2600u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x680633ccu, 0x7c812378u, 0x2800u);
    } else if (!strcmp(argv[1], "relocation-overlap")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d74u, 0x9701fffcu,
            0x5000011eu, 0x2604u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d78u, 0x7f78daeeu);
        hit(NS_DR_STACK_ENGINE_INTERP, 0x68067d74u, 0x9701fffcu,
            0x5000011eu, 0x2704u);
    } else if (!strcmp(argv[1], "relocation-pending")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d74u, 0x9701fffcu,
            0x5000011eu, 0x2604u);
        hit(NS_DR_STACK_ENGINE_JIT, 0x68067d78u, 0x7f78daeeu);
        relocation_chain(NS_DR_STACK_ENGINE_JIT, 0x00100000u);
    } else if (!strcmp(argv[1], "target-mismatch-overflow")) {
        reset_complete(NS_DR_STACK_ENGINE_JIT);
        for (unsigned i = 0; i < 33; ++i) {
            int push_engine = (i & 1) ? NS_DR_STACK_ENGINE_INTERP
                                      : NS_DR_STACK_ENGINE_JIT;
            int return_engine = (i & 1) ? NS_DR_STACK_ENGINE_JIT
                                        : NS_DR_STACK_ENGINE_INTERP;
            uint32_t cell = 0xd000u + i * 4u;
            hit(push_engine, 0x68067d24u, 0x9701fffcu,
                0x1000u + i, cell + 4u);
            hit(push_engine, 0x68067d28u, 0x537d1b78u);
            rts_complete(return_engine, push_engine, cell, 0xdeadu,
                         0x2000u + i);
        }
    } else if (!strncmp(argv[1], "reset-", 6)) {
        const uint32_t pc[] = { 0x6806e9b0u,0x6806e9b4u,0x6806e9b8u,
            0x6806e9bcu,0x6806e9c0u,0x6806e9c4u,0x6806e9c8u,
            0x6806e9ccu,0x6806e9d0u,0x6806e9d4u,0x6806e9d8u,
            0x6806e9dcu,0x6806e9e0u,0x6806e9e4u,0x6806e9e8u };
        const uint32_t op[] = { 0x3b000000u,0x80380000u,0x83180004u,
            0x3b800000u,0x939f0054u,0x3b200027u,0x4d6b5a42u,
            0x3b400000u,0x7c080120u,0x7c0103a6u,0xab780000u,
            0x537d1b78u,0x7fa903a6u,0xaf780002u,0x4e800420u };
        unsigned limit = !strcmp(argv[1], "reset-short") ? 11 : 15;
        for (unsigned i = 0; i < limit; ++i) {
            uint32_t a = (i == 10 || i == 13) ? 0x5000002au : 0;
            if (!strcmp(argv[1], "reset-bad-base") && i == 1) a = 4;
            int engine = (!strcmp(argv[1], "reset-engine-switch") && i == 2)
                ? NS_DR_STACK_ENGINE_INTERP : NS_DR_STACK_ENGINE_JIT;
            uint32_t word = (!strcmp(argv[1], "reset-wrong-opcode") && i == 7)
                ? 0x60000000u : op[i];
            hit(engine, pc[i], word, a);
        }
    } else return 4;
    ns_dr_boundary_report();
    return 0;
}
''', encoding="utf-8")
        compiler = shlex.split(os.environ.get("CXX", "clang++"))
        subprocess.run(compiler + [
            "-std=c++11", "-Wall", "-Wextra", "-Werror",
            "-I" + str(ROOT / "src/include"), str(source),
            str(ROOT / "src/machine/nk_dr_boundary_observer.cpp"),
            str(ROOT / "src/machine/nk_dr_boundary_state.cpp"),
            "-o", str(cls.driver),
        ], check=True, capture_output=True, text=True, timeout=120)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def run_case(self, case):
        result = subprocess.run([str(self.driver), case], text=True,
                                capture_output=True, check=False, timeout=120)
        self.assertEqual(result.returncode, 0, result.stderr)
        return result.stderr

    def test_transition_observer_requires_explicit_opt_in(self):
        for case in ("gate-one", "gate-on", "gate-true"):
            report = self.run_case(case)
            # mode= appeared when #1148 added the narrow "1148" gate value.
            # Pin "full" specifically: the three tokens above must keep meaning
            # the BROAD observer, so a value that silently downgraded them to
            # the narrow mode (which feeds a different receiver entirely) would
            # otherwise still satisfy a mode-agnostic match.
            self.assertIn(
                "[DR-STACK-TRANSITION] observer ARMED mode=full "
                "(fail-closed; retained routes authoritative, "
                "remaining routes evidence-only)",
                report,
            )
            self.assertNotIn("observe-only", report)

    def test_transition_observer_unset_false_and_unknown_emit_no_output_or_state(self):
        for case in ("gate-default", "gate-zero", "gate-off", "gate-false",
                     "gate-unknown"):
            self.assertEqual(self.run_case(case), "")

        # Both engines consult the same code-generation/runtime gate before
        # emitting or executing a hook. The disabled driver call above proves
        # the observer itself also stays silent and state-inert.
        jit = (ROOT / "src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp").read_text()
        interp = (ROOT / "src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp").read_text()
        self.assertRegex(
            jit,
            r"ns_dr_stack_transition_observe_enabled\(\)\s*&&\s*"
            r"ns_dr_stack_transition_is_site\(cur_pc\)",
        )
        self.assertIn(
            "ns_dr_stack_transition_observe_enabled() != 0 &&", interp
        )
        # The observer BLR may clobber cached FPRs (V16-V23); the emitter must
        # drop the FP register cache after the call, not before it (#3478).
        emitter = jit.split("static void emit_dr_stack_transition_instruction(", 1)[1].split("\n}", 1)[0]
        self.assertLess(emitter.index("a64_blr(jit.emit, 16);"), emitter.index("ra_fp_reset(jit);"))

    def test_exact_sequential_event_passes(self):
        report = self.run_case("sequential")
        self.assertIn("verdict=PASS", report)
        self.assertIn("jit_live=2 interp_live=0 started=1 completed=1", report)

    def test_a6_link_and_optimized_unlk_preserve_typed_alias_across_engines(self):
        report = self.run_case("a6-optimized-parity")
        self.assertIn("verdict=PASS", report)
        self.assertIn("[DR-A6-ALIAS] verdict=PASS known=0 valid=0 links=0/8", report)
        self.assertIn("link=1/1 generic=0/0 optimized=1/1", report)
        self.assertIn("engine=1/0/0/1 retries=1 unknown_restore=0", report)

    def test_generic_unlk_transfers_cursor_but_restores_a6_unknown(self):
        report = self.run_case("a6-generic-unknown")
        self.assertIn("verdict=PASS", report)
        self.assertIn("link=1/1 generic=1/1 optimized=0/0", report)
        self.assertIn("unknown_restore=1", report)

    def test_nested_a6_records_are_exact_top_lifo(self):
        report = self.run_case("a6-nested")
        self.assertIn("verdict=PASS", report)
        self.assertIn("links=0/8 link=2/2 generic=0/0 optimized=2/2", report)
        self.assertIn("engine=2/0/0/2", report)

    def test_a6_mismatch_order_opcode_and_engine_fail_closed(self):
        for case, marker in (("a6-numeric-mismatch", "wrong_value=1"),
                             ("a6-wrong-order", "wrong_order=1"),
                             ("a6-wrong-opcode", "wrong_opcode=1"),
                             ("a6-engine-mismatch", "engine_mismatch=1"),
                             ("a6-overlap", "overlap=1")):
            report = self.run_case(case)
            self.assertIn("[DR-A6-ALIAS] verdict=INCONCLUSIVE", report)
            self.assertIn(marker, report)

    def test_foreign_a6_writer_clears_records_and_numeric_equality_cannot_revive(self):
        report = self.run_case("a6-foreign-no-revive")
        self.assertIn("[DR-A6-ALIAS] verdict=INCONCLUSIVE known=0 valid=0 links=0/8", report)
        self.assertIn("foreign_writes=1", report)
        self.assertIn("wrong_value=1", report)

    def test_pinned_a6_writer_opcode_mismatch_is_identity_loss(self):
        report = self.run_case("a6-writer-opcode-mismatch")
        self.assertIn("opcode_mismatch=1", report)
        self.assertIn("writer_opcode_mismatch=1", report)
        self.assertIn("[DR-STACK-EPOCH] verdict=INCONCLUSIVE state=INVALID", report)

    def test_a6_writer_mirror_is_exhaustive_and_only_three_are_admitted(self):
        source = (ROOT / "src/machine/nk_dr_boundary_observer.cpp").read_text()
        body = re.search(r"const A6WriterAdapter kA6Writers\[\] = \{(.*?)\n\};",
                         source, re.S)
        self.assertIsNotNone(body)
        rows = re.findall(r"\{0x([0-9a-f]+)u,0x([0-9a-f]+)u,[^}]+,(true|false)\}",
                          body.group(1))
        self.assertEqual(len(rows), 39)
        self.assertEqual({(pc, op) for pc, op, admitted in rows if admitted == "true"}, {
            ("680661cc", "7c360b78"),
            ("680661f0", "7c761b78"),
            ("6806886c", "7c761b78"),
        })
        self.assertEqual(sum(admitted == "false" for _, _, admitted in rows), 36)

    def test_a5_candidate_return_remains_explicit_reject_in_both_engines(self):
        for case in ("a5-complete-jit", "a5-complete-interp"):
            report = self.run_case(case)
            self.assertIn("[DR-A5-TEMP] verdict=INCONCLUSIVE active=0 route=0", report)
            self.assertIn("return=0/1 tail=0", report)
            self.assertIn("authority=none transition_commit=0 boundary_frames=0", report)
            self.assertIn("[DR-STACK-REJECT] pc=68065970 opcode=38350004", report)

    def test_a5_two_producer_routes_and_retry_are_exact(self):
        report = self.run_case("a5-complete-jit")
        self.assertIn("producer_a=1/1 producer_b=1/1", report)
        self.assertIn("retries=1", report)

    def test_a5_receipt_survives_unrelated_observed_work_after_helper_success(self):
        report = self.run_case("a5-helper-interleaving")
        self.assertIn("[DR-A5-TEMP] verdict=INCONCLUSIVE active=0 route=0", report)
        self.assertIn("producer_a=1/1 producer_b=1/1 return=0/1 tail=0", report)
        self.assertNotIn("[DR-A5-MISMATCH]", report)

    def test_a5_fail_branch_does_not_transfer_authority(self):
        report = self.run_case("a5-fail-branch")
        self.assertIn("[DR-A5-TEMP] verdict=PASS active=0", report)
        self.assertIn("producer_b=0/1 return=0/0 tail=0", report)
        self.assertIn("failed_branch=1", report)

    def test_a5_order_opcode_value_engine_and_pending_fail_closed(self):
        for case, marker in (("a5-wrong-order", "wrong_order=1"),
                             ("a5-wrong-opcode", "wrong_opcode=1"),
                             ("a5-engine-mismatch", "engine_mismatch=1"),
                             ("a5-wrong-value", "wrong_value=1"),
                             ("a5-pending", "pending_shutdown=1")):
            report = self.run_case(case)
            self.assertIn("[DR-A5-TEMP] verdict=INCONCLUSIVE", report)
            self.assertIn(marker, report)
        wrong_order = self.run_case("a5-wrong-order")
        self.assertIn(
            "[DR-A5-MISMATCH] route=2 step=1 "
            "expected=6806596c/480008b0/0 actual=68066220/8098fffc/0 "
            "last=68065968/7c350b78 first_only=1 authority=none",
            wrong_order,
        )

    def test_foreign_a5_writer_clears_temporary_and_cannot_revive(self):
        report = self.run_case("a5-foreign-no-revive")
        self.assertIn("[DR-A5-TEMP] verdict=PASS active=0", report)
        self.assertIn("return=0/0 tail=0", report)
        self.assertIn("foreign_writes=1 foreign_pending=1", report)
        self.assertIn("foreign_pending_first=6806334c/7c952378", report)

    def test_a5_writer_mirror_is_exhaustive_and_only_three_are_admitted(self):
        source = (ROOT / "src/machine/nk_dr_boundary_observer.cpp").read_text()
        body = re.search(r"const A5WriterAdapter kA5Writers\[\] = \{(.*?)\n\};",
                         source, re.S)
        self.assertIsNotNone(body)
        rows = re.findall(r"\{0x([0-9a-f]+)u,0x([0-9a-f]+)u,[^}]+,(true|false)\}",
                          body.group(1))
        self.assertEqual(len(rows), 47)
        self.assertEqual({(pc, op) for pc, op, admitted in rows if admitted == "true"}, {
            ("68065960", "7c350b78"),
            ("68065968", "7c350b78"),
            ("6806336c", "7c751b78"),
        })
        self.assertEqual(sum(admitted == "false" for _, _, admitted in rows), 44)

    def test_abandoned_and_pending_events_fail_closed(self):
        self.assertIn("verdict=INCONCLUSIVE", self.run_case("abandon"))
        pending = self.run_case("pending")
        self.assertIn("verdict=INCONCLUSIVE", pending)
        self.assertIn("pending=1", pending)

    def test_reject_identity_and_opcode_mismatch_fail_closed(self):
        for case, marker in (("reject", "explicit_reject=1"),
                             ("identity", "identity_mismatch=1"),
                             ("opcode", "opcode_mismatch=1")):
            report = self.run_case(case)
            self.assertIn("verdict=INCONCLUSIVE", report)
            self.assertIn(marker, report)
        reject = self.run_case("reject")
        self.assertIn("reject_accounted=1/1", reject)
        self.assertIn(
            "[DR-STACK-REJECT] pc=6806f908 opcode=38210001 kind=1 "
            "hits=1 first=00001000/00000000/00000000 varied=0",
            reject,
        )

    def test_generic_selector_join_completes_with_exact_table_values(self):
        report = self.run_case("generic")
        self.assertIn("verdict=PASS", report)
        self.assertIn("generic=1/1", report)

    def test_reset_retires_pre_epoch_generic_arm(self):
        report = self.run_case("generic-pre-reset-arm")
        self.assertIn("state=VALID", report)
        self.assertIn("generic=1/1", report)
        self.assertIn("invalidations=0", report)

    def test_same_engine_uncommitted_generic_arm_is_superseded(self):
        report = self.run_case("generic-superseded-arm")
        self.assertIn("state=VALID", report)
        self.assertIn("generic=1/1", report)
        self.assertIn("invalidations=0", report)
        self.assertIn("selector_mismatch=0", report)
        self.assertIn("[DR-CURRENT-BANK] verdict=PASS current=2 known=1", report)

    def test_typed_bank_ledger_preserves_known_and_unknown_refs(self):
        report = self.run_case("bank-matrix")
        self.assertIn("verdict=PASS", report)
        self.assertIn(
            "[DR-CURRENT-BANK] verdict=PASS current=3 known=0 "
            "refs=0/1/0 transfers=5 kk=0 ku=2 uk=1 uu=2",
            report,
        )
        self.assertIn("mismatch=0 unclassified=0", report)

    def test_bank_source_mismatch_fails_closed(self):
        report = self.run_case("bank-mismatch")
        self.assertIn("verdict=INCONCLUSIVE", report)
        self.assertIn("current=0 known=0", report)
        self.assertIn("mismatch=1", report)

    def test_numeric_usp_store_never_mints_authority(self):
        report = self.run_case("usp-numeric-no-mint")
        self.assertIn("verdict=PASS", report)
        self.assertIn("current=1 known=0 refs=0/1/0", report)

    def test_fixed_join_completes_or_abandons_as_one_transition(self):
        report = self.run_case("fixed")
        self.assertIn("verdict=PASS", report)
        self.assertIn("fixed=1/1 fixed_abandoned=0", report)
        abandoned = self.run_case("fixed-abandon")
        self.assertIn("verdict=INCONCLUSIVE", abandoned)
        self.assertIn("fixed_abandoned=1", abandoned)

    def test_fully_banked_exception_entry_commits_in_both_engines(self):
        for case, engine in (("exception-jit", "1/0/0/0"),
                             ("exception-interp", "0/0/0/1")):
            report = self.run_case(case)
            self.assertIn("verdict=PASS", report)
            self.assertIn(
                "[DR-EXCEPTION-BOUNDARY] verdict=PASS committed=1/1 "
                "retained=1/8 engine=" + engine,
                report,
            )
            self.assertIn("banked=1 inherited=0 unbanked=0 unknown_bank=0", report)

    def test_nested_exception_entries_retain_lifo_frames(self):
        report = self.run_case("exception-nested")
        self.assertIn("verdict=PASS", report)
        self.assertIn("committed=2/2 retained=2/8 engine=2/0/0/0", report)
        self.assertIn("depth=2 pending=0", report)
        retained = [line for line in report.splitlines()
                    if line.startswith("[DR-EXCEPTION-RETAINED]")]
        self.assertEqual(len(retained), 2)
        self.assertIn("index=0 top=0 frame=68110001 frame_r1=00001ff8", retained[0])
        self.assertIn("index=1 top=1 frame=68110002 frame_r1=00001ef8", retained[1])
        for line in retained:
            self.assertIn("authority_live=1 authority=evidence-report/no-mutation", line)

    def test_inherited_current_bank_commits_nested_lifo_and_typed_context(self):
        report = self.run_case("exception-inherited")
        self.assertIn("committed=2/2 retained=2/8", report)
        self.assertIn("banked=1 inherited=1 unbanked=0 unknown_bank=0", report)
        self.assertIn("depth=2 pending=0", report)
        typed = self.run_case("exception-inherited-typed")
        self.assertIn("committed=1/1 retained=1/8", typed)
        self.assertIn("banked=0 inherited=1 unbanked=0 unknown_bank=0", typed)

    def test_inherited_entry_is_restartable_but_engine_and_overlap_fail_closed(self):
        retry = self.run_case("exception-inherited-retry")
        self.assertIn("committed=2/2 retained=2/8", retry)
        self.assertIn("retries=2", retry)
        cross = self.run_case("exception-inherited-cross-engine")
        self.assertIn("verdict=INCONCLUSIVE", cross)
        self.assertIn("engine_mismatch=1", cross)
        overlap = self.run_case("exception-inherited-overlap")
        self.assertIn("verdict=INCONCLUSIVE", overlap)
        self.assertIn("overlap=1", overlap)

    def test_inherited_entry_rejects_unknown_suspended_and_authority_drift(self):
        for case in ("exception-inherited-unknown",
                     "exception-inherited-suspended"):
            report = self.run_case(case)
            self.assertIn("committed=0/0 retained=0/8", report)
            self.assertIn("inherited=0 unbanked=1 unknown_bank=1", report)
        drift = self.run_case("exception-inherited-drift")
        self.assertIn("verdict=INCONCLUSIVE", drift)
        self.assertIn("committed=1/2 retained=0/8", drift)
        self.assertIn("repeated=1 boundary_censors=1 censored_frames=1 censor_failures=0", drift)
        self.assertIn("[DR-STACK-EPOCH] verdict=INCONCLUSIVE state=INVALID", drift)

    def test_authority_loss_censors_without_pop_and_new_authority_repopulates(self):
        report = self.run_case("exception-authority-repopulate")
        self.assertIn("boundary_censors=1 censored_frames=1 censor_failures=0", report)
        self.assertIn("committed=2/2 retained=1/8", report)
        self.assertIn("entered=2 depth=1 max_depth=1", report)
        self.assertIn("boundary_pop=0", report)
        self.assertIn("rte_boundary_pop=0", report)

    def test_repeated_empty_invalidation_does_not_rotate_boundary_state(self):
        report = self.run_case("authority-empty-repeated-invalidation")
        self.assertIn("invalidations=1 repeated=1", report)
        self.assertIn("boundary_censors=0 censored_frames=0 censor_failures=0", report)
        self.assertIn("committed=0/0 retained=0/8", report)
        observer = (ROOT / "src/machine/nk_dr_boundary_observer.cpp").read_text()
        self.assertIn("g_state.initialized() && g_state.depth() > 0", observer)

    def test_inherited_top_is_authoritatively_popped_by_rte(self):
        report = self.run_case("exception-inherited-rte")
        self.assertIn("committed=2/2 retained=1/8", report)
        self.assertIn("opened=0/1/0 completed=0/1/0", report)
        self.assertIn("rte_boundary_pop=1 rte_boundary_stage=1", report)
        self.assertIn("rte_engine=1/0/0/0", report)

    def test_measured_non_aline_vectors_use_the_common_authenticated_rte_lifecycle(self):
        # #681 archive runs 20260820-230003.81116/230356.86710 measured
        # vectors $58/$68 entering through d7cc and resuming these System PCs.
        # Pin those identities through both engines so Finder's A-line-only
        # population cannot accidentally narrow the common producer contract.
        for case, vector, engine in (
            ("exception-rte-vector58-jit", "00000058", "1/0/0/0"),
            ("exception-rte-vector68-interp", "00000068", "0/0/0/1"),
        ):
            report = self.run_case(case)
            self.assertIn("[DR-EXCEPTION-BOUNDARY] verdict=PASS committed=1/1", report)
            self.assertIn("rte_boundary_pop=1 rte_boundary_stage=1", report)
            self.assertIn("rte_engine=" + engine, report)
            self.assertIn("[DR-EXCEPTION-VECTOR] vector=" + vector + " hits=1", report)

    def test_full_shadow_guest_rte_consumes_only_exact_top(self):
        top = self.run_case("exception-inherited-rte")
        self.assertIn("[DR-EXCEPTION-LIFETIME] verdict=PASS entered=2 depth=1", top)
        self.assertIn("guest=1/1/1 armed=1/0/0 consumed=1", top)
        deeper = self.run_case("exception-shadow-deeper")
        self.assertIn("entered=2 depth=0 max_depth=2", deeper)
        self.assertIn("boundary_censors=1 censored_frames=2 censor_failures=0", deeper)
        self.assertIn("rte_boundary_pop=0", deeper)
        self.assertIn("rte_boundary_rejected=1", deeper)

    def test_format0_rte_is_an_exact_shadow_only_eight_byte_route(self):
        for case, engine in (("rte-format0-jit", "1/0/0/0"),
                             ("rte-format0-interp", "0/0/0/1")):
            report = self.run_case(case)
            self.assertIn("[DR-EXCEPTION-LIFETIME] verdict=PASS", report)
            self.assertIn("format0=1/1/1 rejected=0", report)
            self.assertIn("guest_top=1/0", report)
            self.assertIn("rte_boundary_pop=1 rte_boundary_stage=1", report)
            self.assertIn("rte_engine=" + engine, report)
        mixed = self.run_case("rte-format0-mixed")
        self.assertIn("[DR-EXCEPTION-LIFETIME] verdict=INCONCLUSIVE", mixed)
        self.assertIn("rte_boundary_pop=0", mixed)
        self.assertIn("rte_boundary_rejected=1", mixed)
        retry = self.run_case("rte-format0-retry")
        self.assertIn("format0=1/1/1 rejected=0 retry=2", retry)
        self.assertIn("rte_boundary_retry=1", retry)

    def test_format0_rte_rejects_partial_or_unclassified_sr_routes(self):
        malformed = self.run_case("rte-format0-malformed")
        self.assertIn("[DR-EXCEPTION-LIFETIME] verdict=INCONCLUSIVE", malformed)
        self.assertIn("format0=0/0/0 rejected=1", malformed)
        alternate = self.run_case("rte-format0-0e7d")
        self.assertIn("[DR-EXCEPTION-LIFETIME] verdict=INCONCLUSIVE", alternate)
        self.assertIn("format0=0/1/0 rejected=1", alternate)

    def test_format0_rte_nested_windows_consume_strict_top_first(self):
        report = self.run_case("rte-format0-nested")
        self.assertIn("[DR-EXCEPTION-LIFETIME] verdict=PASS entered=2 depth=0", report)
        self.assertIn("format0=2/2/2 rejected=0", report)
        self.assertIn("rte_boundary_pop=2", report)

    def test_full_shadow_fe01_requires_adjacent_prelude_and_exact_tail(self):
        report = self.run_case("exception-shadow-fe01")
        self.assertIn("[DR-EXCEPTION-LIFETIME] verdict=PASS entered=1 depth=0", report)
        self.assertIn("fe01=1/1/1 armed=1/0/0 consumed=1", report)
        self.assertIn("fe01_prelude=1 abandoned=0", report)

    def test_full_shadow_target_skip_and_interleave_are_fail_closed(self):
        mismatch = self.run_case("exception-shadow-target-mismatch")
        self.assertIn("[DR-EXCEPTION-LIFETIME] verdict=INCONCLUSIVE", mismatch)
        self.assertIn("target_mismatch=1", mismatch)
        skip = self.run_case("exception-shadow-skip")
        self.assertIn("[DR-EXCEPTION-LIFETIME] verdict=INCONCLUSIVE", skip)
        self.assertIn("order=1", skip)
        interleave = self.run_case("exception-shadow-interleave")
        self.assertIn("entered=2 depth=1 max_depth=2", interleave)
        self.assertIn("guest=2/2/1 armed=1/1/0 consumed=1", interleave)

    def test_full_shadow_overflow_is_loud_and_never_hidden_by_retention_cap(self):
        report = self.run_case("exception-shadow-overflow")
        self.assertIn("[DR-EXCEPTION-LIFETIME] verdict=INCONCLUSIVE", report)
        self.assertIn("entered=256 depth=256 max_depth=256 cap=256 overflow=1", report)
        self.assertIn("[DR-EXCEPTION-FIRST-OVERFLOW]", report)
        self.assertIn("depth=256 incoming=", report)
        self.assertIn("first_only=1 authority=none", report)
        self.assertIn("[DR-EXCEPTION-BOUNDARY] verdict=INCONCLUSIVE committed=8/8", report)

    def test_zero_key_shadow_uses_exact_bank_identity_not_numeric_context(self):
        matched = self.run_case("exception-shadow-zero-key-bank")
        self.assertIn("rte_boundary_pop=0", matched)
        self.assertIn("rte_boundary_rejected=1", matched)

        foreign = self.run_case("exception-shadow-zero-key-foreign-bank")
        self.assertIn("guest=0/1/0 armed=0/0/1 consumed=0", foreign)
        self.assertIn("absent=0/1", foreign)

        generation = self.run_case("exception-shadow-zero-key-foreign-generation")
        self.assertIn("guest=0/1/0 armed=0/0/1 consumed=0", generation)
        self.assertIn("absent=0/1", generation)

        observer = (ROOT / "src/machine/nk_dr_boundary_observer.cpp").read_text()
        for guard in (
            "f.authority_bank != w.authority_bank",
            "f.authority_owner != w.authority_owner",
            "f.authority_generation != w.authority_generation",
            "f.authority_stack.same_claim(w.authority_stack)",
        ):
            self.assertIn(guard, observer)

    def test_rte_tail_accepts_only_exact_monotonic_suspended_receipt_lineage(self):
        advanced = self.run_case("exception-shadow-rte-suspended-lineage")
        # The second save arrives while the authenticated RTE return transaction
        # is pending. Context adoption must reject instead of borrowing or
        # clearing that unrelated transaction.
        self.assertIn("typed_save=1 untyped_save=0 typed_restore=1", advanced)
        self.assertIn("transition_rejected=1", advanced)
        self.assertIn("state=INVALID", advanced)
        self.assertIn("rte_boundary_rejected=1", advanced)

        poisoned = self.run_case("exception-shadow-rte-poisoned-lineage")
        self.assertIn("poisons=1", poisoned)
        self.assertIn("guest=0/1/0 armed=1/0/0 consumed=0", poisoned)
        self.assertIn("rte_boundary_rejected=1", poisoned)

        replaced = self.run_case("exception-shadow-rte-replaced-lineage")
        self.assertIn("typed_save=1 untyped_save=0 typed_restore=1", replaced)
        self.assertIn("transition_rejected=1", replaced)
        self.assertIn("guest=0/1/0 armed=1/0/0 consumed=0", replaced)
        self.assertIn("rte_boundary_rejected=1", replaced)

        observer = (ROOT / "src/machine/nk_dr_boundary_observer.cpp").read_text()
        self.assertIn("receipt.version >= w.context_receipt_version", observer)
        self.assertIn("w.authority_context_key == 0", observer)
        self.assertIn("receipt.snapshot.owner == owner", observer)
        self.assertIn("receipt.snapshot.generation == generation", observer)
        self.assertIn("receipt.snapshot.ref[bank].same_claim(stack)", observer)
        self.assertIn("A wrapped/replaced version cannot be ordered", observer)

    def test_suspended_rte_arm_uses_only_exact_typed_receipt_snapshot(self):
        matched = self.run_case("exception-shadow-rte-suspended-arm")
        self.assertIn("state=INVALID", matched)
        self.assertIn("typed_save=2 untyped_save=0 typed_restore=1", matched)
        self.assertIn("rte_boundary_rejected=1", matched)

        replaced = self.run_case("exception-shadow-rte-suspended-arm-replaced")
        self.assertIn("state=INVALID", replaced)
        self.assertIn("rte_boundary_rejected=1", replaced)

        revoked = self.run_case("exception-shadow-rte-suspended-arm-revoked")
        self.assertIn("poisons=1", revoked)
        self.assertIn("retained=0/8", revoked)
        self.assertIn("guest=0/1/0 armed=0/0/1 consumed=0", revoked)

    def test_aline_continuation_receipt_retires_exact_top_in_both_engines(self):
        for case in ("aline-retire-dfbe-jit", "aline-retire-dfde-interp"):
            report = self.run_case(case)
            self.assertIn("[DR-EXCEPTION-LIFETIME] verdict=PASS entered=1 depth=0", report)
            self.assertIn("aline_slot=1/1 abandoned=0", report)
            self.assertIn("aline_rts=1/1/1", report)
            self.assertIn("authority=retained-exception boundary_pop=1", report)
        retry = self.run_case("aline-retire-dfbe-jit")
        self.assertIn("retries=2", retry)

    def test_aline_continuation_join_is_engine_neutral_but_never_authoritative(self):
        report = self.run_case("aline-retire-mixed")
        self.assertIn("[DR-EXCEPTION-LIFETIME] verdict=PASS entered=1 depth=0", report)
        self.assertIn("aline_slot=1/1 abandoned=0 aline_rts=1/1/1", report)
        self.assertIn("authority=retained-exception boundary_pop=1", report)

    def test_aline_slot_rejects_malformed_source_cursor_and_store_shape(self):
        for case in ("aline-slot-wrong-source", "aline-slot-wrong-base",
                     "aline-slot-wrong-displacement"):
            report = self.run_case(case)
            self.assertIn("[DR-EXCEPTION-LIFETIME] verdict=INCONCLUSIVE", report)
            self.assertIn("aline_slot=0/1 abandoned=1", report)
            self.assertIn("aline_value=1", report)
            self.assertIn("aline_rts=0/0/0", report)
        self.assertIn("split=handler:0/source:1/base:0/displacement:0",
                      self.run_case("aline-slot-wrong-source"))
        self.assertIn("split=handler:0/source:0/base:1/displacement:0",
                      self.run_case("aline-slot-wrong-base"))
        displaced = self.run_case("aline-slot-wrong-displacement")
        self.assertIn("split=handler:0/source:0/base:0/displacement:1", displaced)
        self.assertIn("[DR-ALINE-FIRST-MISMATCH] cause=displacement", displaced)
        successor = self.run_case("aline-slot-wrong-successor")
        self.assertIn("[DR-EXCEPTION-LIFETIME] verdict=INCONCLUSIVE", successor)
        self.assertIn("aline_slot=0/1 abandoned=1", successor)
        self.assertIn("aline_opcode=1", successor)

    def test_aline_authority_cannot_recover_after_malformed_or_invalid_prefix(self):
        malformed = self.run_case("aline-slot-wrong-then-valid")
        self.assertIn("retained=1/8", malformed)
        self.assertIn("boundary_pop=0 boundary_stage=0 boundary_rejected=1", malformed)
        self.assertNotIn("authority=retained-exception boundary_pop=1", malformed)

        invalid = self.run_case("aline-slot-invalid-engine")
        self.assertIn("retained=1/8", invalid)
        self.assertIn("aline_engine=1", invalid)
        self.assertIn("boundary_pop=0 boundary_stage=0 boundary_rejected=1", invalid)
        self.assertNotIn("authority=retained-exception boundary_pop=1", invalid)

    def test_aline_rts_requires_exact_target_and_top_receipted_cursor(self):
        malformed = self.run_case("aline-rts-malformed")
        self.assertIn("[DR-EXCEPTION-LIFETIME] verdict=INCONCLUSIVE", malformed)
        self.assertIn("aline_slot=1/1 abandoned=0", malformed)
        self.assertIn("aline_rts=0/1/0", malformed)
        self.assertIn("aline_value=1", malformed)
        self.assertIn("boundary_pop=0 boundary_stage=0 boundary_rejected=1", malformed)
        self.assertIn("state=VALID", malformed)
        preserved = self.run_case("aline-reject-preserves-context-authority")
        self.assertIn("boundary_pop=0 boundary_stage=0 boundary_rejected=1", preserved)
        self.assertIn("typed_save=1 untyped_save=0 typed_restore=1", preserved)
        self.assertIn("poisons=0", preserved)
        for case, depth in (("aline-rts-dfc6-ignored", 1),
                            ("aline-rts-deeper-ignored", 2)):
            report = self.run_case(case)
            self.assertIn("[DR-EXCEPTION-LIFETIME] verdict=PASS", report)
            self.assertIn("depth=%u" % depth, report)
            self.assertIn("aline_rts=0/0/0", report)
            self.assertIn("authority=none boundary_pop=0", report)


    def test_aline_rtd_census_authenticates_and_consumes_both_engines(self):
        for case in ("aline-rtd-jit", "aline-rtd-mixed"):
            report = self.run_case(case)
            self.assertIn("[DR-ALINE-RTD] verdict=PASS slot=1/1 route=1/1", report)
            self.assertIn("entered=1 depth=0", report)
            self.assertIn("authority=none shadow_consume=1 boundary_pop=0", report)

    def test_aline_logical_top_skips_interleaved_foreign_context(self):
        report = self.run_case("aline-retire-interleaved-foreign")
        self.assertIn("entered=9 depth=8 max_depth=9", report)
        self.assertIn("aline_slot=1/1 abandoned=0", report)
        self.assertIn("aline_rts=1/1/1", report)
        self.assertIn("aline_context=0", report)

        replaced = self.run_case("aline-retire-replaced-bank")
        self.assertIn("entered=1 depth=1", replaced)
        self.assertIn("aline_slot=1/1 abandoned=0", replaced)
        self.assertIn("aline_rts=0/1/0", replaced)
        self.assertIn("aline_context=1", replaced)

        suspended = self.run_case("aline-retire-suspended-frame")
        self.assertIn("state=SUSPENDED", suspended)
        self.assertIn("entered=1 depth=0", suspended)
        self.assertIn("aline_slot=1/1 abandoned=0", suspended)
        self.assertIn("aline_rts=1/1/1", suspended)
        self.assertIn("aline_context=0", suspended)

        context_drift = self.run_case("aline-retire-context-drift")
        self.assertIn("boundary_pop=0 boundary_stage=0 boundary_rejected=1",
                      context_drift)
        self.assertIn("state=SUSPENDED", context_drift)

        ambiguous = self.run_case("aline-slot-ambiguous-authority")
        self.assertIn("entered=2 depth=2", ambiguous)
        self.assertIn("aline_slot=0/1 abandoned=1", ambiguous)
        self.assertIn("aline_overlap=1", ambiguous)

    def test_aline_rtd_census_splits_target_and_immediate_failures(self):
        target = self.run_case("aline-rtd-wrong-target")
        self.assertIn("[DR-ALINE-RTD] verdict=INCONCLUSIVE", target)
        self.assertIn("route=0/1", target)
        self.assertIn("target=1 immediate=0", target)
        immediate = self.run_case("aline-rtd-wrong-immediate")
        self.assertIn("route=0/1", immediate)
        self.assertIn("target=0 immediate=1", immediate)

    def test_exception_entry_fails_closed_on_engine_and_frame_mismatch(self):
        cross = self.run_case("exception-cross-engine")
        self.assertIn("verdict=INCONCLUSIVE", cross)
        self.assertIn("engine_mismatch=1", cross)
        wrong = self.run_case("exception-wrong-r1")
        self.assertIn("verdict=INCONCLUSIVE", wrong)
        self.assertIn("wrong_value=1", wrong)
        saved = self.run_case("exception-saved-pc-replay")
        self.assertIn("verdict=INCONCLUSIVE", saved)
        self.assertIn("wrong_value=1", saved)

    def test_exception_entry_exact_replays_are_restartable(self):
        report = self.run_case("exception-retry")
        self.assertIn("verdict=PASS", report)
        self.assertIn("committed=1/1 retained=1/8", report)
        self.assertIn("retries=2", report)

    def test_unbanked_frame_start_remains_census_only(self):
        report = self.run_case("exception-unbanked")
        self.assertIn("verdict=PASS", report)
        self.assertIn("committed=0/0 retained=0/8", report)
        self.assertIn("unbanked=1", report)

    def test_movec_vbr_is_semantic_only_after_exact_successor(self):
        report = self.run_case("movec-vbr")
        self.assertIn("verdict=PASS", report)
        self.assertIn("semantic=2 explicit_reject=0", report)
        self.assertIn("movec_vbr=1/1 movec_stack=0 movec_abandoned=0", report)

    def test_movec_stack_selector_and_abandonment_fail_closed(self):
        for selector in ("48", "4c", "50", "58"):
            stack = self.run_case("movec-selector-" + selector)
            self.assertIn("verdict=INCONCLUSIVE", stack)
            self.assertIn("semantic=0 explicit_reject=2", stack)
            self.assertIn("movec_vbr=0/1 movec_stack=1 movec_abandoned=0", stack)
            self.assertIn("reject_accounted=2/2", stack)
        nonbank = self.run_case("movec-selector-60")
        self.assertIn("state=VALID serial=1", nonbank)
        self.assertIn("current=2 known=1 refs=0/1/0", nonbank)
        abandoned = self.run_case("movec-abandon")
        self.assertIn("verdict=INCONCLUSIVE", abandoned)
        self.assertIn("explicit_reject=1", abandoned)
        self.assertIn("movec_abandoned=1", abandoned)
        for case, marker in (
                ("movec-wrong-opcode", "opcode_mismatch=1"),
                ("movec-successor-alone", "explicit_reject=1"),
                ("movec-identity-loss", "identity_mismatch=1")):
            report = self.run_case(case)
            self.assertIn("verdict=INCONCLUSIVE", report)
            self.assertIn(marker, report)

    def test_reset_context_completes_only_at_first_dispatch(self):
        report = self.run_case("reset-complete")
        self.assertIn("verdict=PASS", report)
        self.assertIn("semantic=2 explicit_reject=0", report)
        self.assertIn("reset=1/1 reset_abandoned=0 reset_base_mismatch=0", report)

    def test_independent_reset_dispatch_tail_is_census_only(self):
        report = self.run_case("reset-orphan-dispatch-tail")
        self.assertIn("[DR-STACK-EPOCH] verdict=INCONCLUSIVE state=VALID", report)
        self.assertIn("explicit_reject=4", report)
        self.assertIn("reject_accounted=4/4", report)
        self.assertIn(
            "[DR-STACK-EPOCH] verdict=INCONCLUSIVE state=VALID serial=1 opens=1 "
            "rotations=0 suspensions=0 invalidations=0 repeated=0 "
            "boundary_censors=0 censored_frames=0 censor_failures=0 "
            "pending_shutdown=0 authority=none",
            report,
        )

    def test_reset_context_fail_closed_controls(self):
        for case, marker in (
                ("reset-short", "pending=1"),
                ("reset-bad-base", "reset_base_mismatch=1"),
                ("reset-engine-switch", "reset_abandoned=1"),
                ("reset-wrong-opcode", "opcode_mismatch=1")):
            report = self.run_case(case)
            self.assertIn("verdict=INCONCLUSIVE", report)
            self.assertIn(marker, report)
            self.assertIn("[DR-STACK-EPOCH] verdict=INCONCLUSIVE", report)
            self.assertIn("state=INVALID", report)

    def test_epoch_stays_unestablished_before_authenticated_reset(self):
        report = self.run_case("sequential")
        self.assertIn(
            "[DR-STACK-EPOCH] verdict=INCONCLUSIVE state=UNESTABLISHED "
            "serial=0 opens=0 rotations=0 suspensions=0 invalidations=0 repeated=0 "
            "boundary_censors=0 censored_frames=0 censor_failures=0 "
            "pending_shutdown=0 authority=none",
            report,
        )

    def test_reject_invalidates_private_epoch_state(self):
        report = self.run_case("reject")
        self.assertIn("[DR-STACK-EPOCH] verdict=INCONCLUSIVE state=INVALID", report)
        self.assertIn("serial=0 opens=0 rotations=0 suspensions=0 invalidations=1", report)

    def test_census_reject_preserves_authenticated_bank_authority(self):
        report = self.run_case("census-reject")
        self.assertIn("explicit_reject=1", report)
        self.assertIn("[DR-STACK-EPOCH] verdict=INCONCLUSIVE state=VALID", report)
        self.assertIn("[DR-CURRENT-BANK] verdict=INCONCLUSIVE current=2 known=1", report)

    def test_tuple_capacity_loss_is_inconclusive_without_revoking_bank(self):
        report = self.run_case("tuple-overflow")
        self.assertIn("tuple_overflow=1", report)
        self.assertIn("[DR-STACK-EPOCH] verdict=INCONCLUSIVE state=VALID", report)
        self.assertIn("[DR-CURRENT-BANK] verdict=INCONCLUSIVE current=2 known=1", report)

    def test_epoch_join_attributes_all_engine_pairings(self):
        report = self.run_case("ordinary-matrix")
        self.assertIn("[DR-ORDINARY-JOIN] verdict=PASS epoch=1 authority=none", report)
        self.assertIn("push=2/2", report)
        self.assertIn("top=1/1/1/1", report)
        self.assertIn("successor=1/1/1/1 successor_completed=4", report)
        self.assertIn("unmatched=0/0", report)

    def test_aline_is_excluded_and_pre_reset_events_are_stale(self):
        aline = self.run_case("ordinary-aline")
        self.assertIn("push=0/0", aline)
        self.assertIn("unmatched=1/0", aline)
        self.assertIn("aline_excluded=1/0", aline)
        stale = self.run_case("ordinary-pre-reset")
        self.assertIn("stale_push=0/1 stale_pop=0/1", stale)
        self.assertIn("top=0/0/0/0", stale)

    def test_invalidation_censors_outstanding_join_and_stale_return_cannot_match(self):
        report = self.run_case("ordinary-invalidation")
        self.assertIn("[DR-STACK-EPOCH] verdict=INCONCLUSIVE state=INVALID", report)
        self.assertIn("censored_invalidation=1/0", report)
        self.assertIn("stale_push=0/0 stale_pop=0/1", report)
        self.assertIn("top=0/0/0/0", report)
        self.assertIn("receipts=0/32", report)

    def test_deeper_return_censors_entries_above_the_match(self):
        report = self.run_case("ordinary-deeper")
        self.assertIn("deeper=0/1/0/0", report)
        self.assertIn("censored_deeper=1/1 outstanding=0/0", report)
        self.assertIn(
            "kind=DEEPER epoch=1 event=4 cell=00005000 return_engine=1 "
            "match_site=0 match_engine=0 match_event=1 match_saved_r24=00001111 "
            "returned_r24=00001111 successor_r1=00005000 successor_engine=0",
            report,
        )
        self.assertIn("active=1/0,0/1,0/0,0/0,1/0,0/0", report)
        self.assertIn("censored=0/0,0/1,0/0,0/0,1/0,0/0 authority=none", report)

    def test_unmatched_receipt_snapshots_outstanding_sites_and_engines(self):
        report = self.run_case("ordinary-unmatched-outstanding")
        self.assertIn("unmatched=1/0", report)
        self.assertIn(
            "kind=UNMATCHED epoch=1 event=2 cell=00007100 return_engine=0 "
            "match_site=255 match_engine=255 match_event=0 match_saved_r24=00000000 "
            "returned_r24=00007777 successor_r1=00007100 successor_engine=1",
            report,
        )
        self.assertIn("active=0/0,0/0,0/0,0/1,0/0,0/0", report)
        self.assertIn("censored=0/0,0/0,0/0,0/0,0/0,0/0 authority=none", report)

    def test_exceptional_receipt_overflow_preserves_epoch(self):
        report = self.run_case("ordinary-receipt-overflow")
        self.assertIn("state=VALID serial=1", report)
        self.assertIn("receipt_overflow=1", report)
        self.assertIn("receipts=32/32", report)

    def test_epoch_rotation_never_promotes_a_stale_cell_to_a_match(self):
        report = self.run_case("ordinary-rotation")
        self.assertIn("state=VALID serial=2 opens=1 rotations=1", report)
        self.assertIn("censored_rotation=1/0", report)
        self.assertIn("cross_epoch=0/1/0/0", report)
        self.assertIn("top=0/0/0/0", report)
        self.assertIn("successor=0/0/1/0 successor_completed=1", report)
        self.assertIn("receipts=0/32", report)

    def test_rts_result_is_only_authenticated_at_exact_successor(self):
        for case, marker in (
                ("ordinary-successor-r1", "successor_r1_mismatch=1"),
                ("ordinary-successor-opcode", "successor_opcode_mismatch=1"),
                ("ordinary-successor-intervening", "successor_abandoned=1")):
            report = self.run_case(case)
            self.assertIn("[DR-STACK-EPOCH] verdict=INCONCLUSIVE state=INVALID", report)
            self.assertIn(marker, report)
            self.assertIn("successor_completed=0", report)
        orphan = self.run_case("ordinary-successor-orphan")
        self.assertIn("[DR-STACK-EPOCH] verdict=PASS state=VALID", orphan)
        self.assertIn("rotations=1", orphan)
        self.assertIn("orphan=1", orphan)
        self.assertIn("successor_completed=0", orphan)

    def test_pending_rts_result_never_reports_pass(self):
        report = self.run_case("ordinary-successor-pending")
        self.assertIn("[DR-ORDINARY-JOIN] verdict=INCONCLUSIVE", report)
        self.assertIn("successor_pending=1", report)
        self.assertIn("successor_completed=0", report)

    def test_target_lifecycle_false_consumption_invalidates_relocation(self):
        report = self.run_case("target-false-consumption")
        self.assertIn("[DR-ORDINARY-BOUNDARY] verdict=INCONCLUSIVE", report)
        self.assertIn("wrong_continuation=1", report)
        self.assertIn("[DR-R1-RELOCATION] verdict=INCONCLUSIVE", report)
        self.assertIn("disposition=CENSORED_INVALIDATION", report)

    def test_target_matching_top_and_nontarget_are_bounded(self):
        match = self.run_case("target-match")
        self.assertIn("lifecycles=1/64 mismatches=0/32", match)
        self.assertIn("disposition=TOP_MATCH", match)
        ignored = self.run_case("target-nontarget")
        self.assertIn("lifecycles=0/64 mismatches=0/32", ignored)
        self.assertNotIn("[DR-BSR-LIFECYCLE]", ignored)

    def test_top_mismatch_receipt_overflow_preserves_epoch(self):
        report = self.run_case("target-mismatch-overflow")
        self.assertIn("state=VALID serial=1", report)
        self.assertIn("mismatches=32/32", report)
        self.assertIn("mismatch_overflow=1", report)

    def test_r1_relocation_exact_chain_and_engine_matrix(self):
        for pair in range(4):
            report = self.run_case("relocation-matrix-%d" % pair)
            expected = ["1/0/0/0", "0/1/0/0", "0/0/1/0", "0/0/0/1"][pair]
            self.assertIn("[DR-R1-BASE] verdict=PASS armed=1 completed=1", report)
            self.assertIn("engine=" + expected, report)
            self.assertIn("pc=680971e0", report)
            self.assertIn("pc=68060fb8", report)
            self.assertIn("[DR-R1-RELOCATION] verdict=PASS armed=1 completed=1", report)
            self.assertIn("[DR-ORDINARY-BOUNDARY] verdict=PASS call=1/1 return=1/1", report)
            self.assertIn("engine=" + expected, report)
            self.assertIn("depth=0 pending=0 bank=2 known=1", report)
            self.assertIn("engine=" + expected, report)
            top = ["1/0/0/0", "0/1/0/0", "0/0/1/0", "0/0/0/1"][pair]
            self.assertIn("top=" + top, report)
            self.assertIn("unmatched=0/0", report)
            self.assertIn("index=2 pc=680efeb0", report)
            if pair == 3:
                self.assertIn("pre_a=00100004 pre_b=00000000 post=10000000", report)

    def test_r1_base_selection_fails_closed(self):
        for case, marker in (
                ("base-wrong-opcode", "wrong_opcode=1"),
                ("base-wrong-value", "wrong_value=1"),
                ("base-missing-successor", "missing_successor=1"),
                ("base-wrong-order", "wrong_order=1"),
                ("base-alternate-branch", "alternate_branch=1"),
                ("base-pending", "pending_shutdown=1"),
                ("base-epoch-loss", "epoch_loss=1")):
            report = self.run_case(case)
            self.assertIn("[DR-R1-BASE] verdict=INCONCLUSIVE", report)
            self.assertIn(marker, report)
            self.assertIn("authority=none", report)
            if case != "base-epoch-loss":
                self.assertIn("[DR-STACK-EPOCH] verdict=INCONCLUSIVE state=INVALID", report)

    def test_boundary_adoption_fails_closed_without_forging_stack_authority(self):
        unknown = self.run_case("boundary-unknown-bank")
        self.assertIn("[DR-ORDINARY-BOUNDARY] verdict=INCONCLUSIVE call=0/0", unknown)
        self.assertIn("unknown_bank=1", unknown)
        self.assertIn("known=0", unknown)
        wrong = self.run_case("boundary-wrong-successor")
        self.assertIn("wrong_successor=1", wrong)
        self.assertIn("aborted=1", wrong)
        self.assertIn("pending=0", wrong)
        epoch = self.run_case("boundary-epoch-loss")
        self.assertIn("epoch_loss=1", epoch)
        self.assertIn("aborted=1", epoch)
        self.assertIn("pending=0", epoch)
        retry = self.run_case("boundary-retry")
        self.assertIn("[DR-ORDINARY-BOUNDARY] verdict=PASS call=1/1 return=1/1", retry)
        self.assertIn("retries=2", retry)
        self.assertIn("depth=0 pending=0", retry)

    def test_exact_ordinary_jsr_adopts_across_both_engines(self):
        for pair in range(4):
            report = self.run_case(f"ordinary-jsr-matrix-{pair}")
            self.assertIn(
                "[DR-ORDINARY-JSR] verdict=PASS producer=50066592 "
                "continuation=50066594 armed=1 completed=1",
                report,
            )
            self.assertIn("call=1/1 return=1/1", report)
            self.assertIn("depth=0 pending=0", report)

    def test_inner_activation_return_commits_after_first_fetch_in_both_engines(self):
        for pair in range(4):
            report = self.run_case(f"activation-matrix-{pair}")
            self.assertIn("[DR-ACTIVATION-LIFETIME] verdict=PASS", report)
            self.assertIn("started=1 staged=1 completed=1", report)
            self.assertIn("[DR-ORDINARY-BOUNDARY] verdict=PASS call=1/1 return=1/1", report)
            self.assertIn("numeric_mint=0 coverage=activation-v02.27-exact", report)
            self.assertIn("foreign_writes=0", report)

    def test_inner_activation_rejects_orphan_and_wrong_continuation(self):
        orphan = self.run_case("activation-orphan")
        self.assertIn("[DR-ACTIVATION-LIFETIME] verdict=INCONCLUSIVE", orphan)
        self.assertIn("started=0 staged=0 completed=0 boundary_pop=0", orphan)
        wrong = self.run_case("activation-wrong-continuation")
        self.assertIn("[DR-ACTIVATION-LIFETIME] verdict=INCONCLUSIVE", wrong)
        self.assertIn("wrong_continuation=1", wrong)
        self.assertIn("return=0/1", wrong)
        no_revive = self.run_case("activation-no-revive")
        self.assertIn("[DR-ACTIVATION-LIFETIME] verdict=INCONCLUSIVE", no_revive)
        self.assertIn("return=0/1", no_revive)

    def test_activation_without_call_authority_retires_only_typed_a6_alias(self):
        report = self.run_case("activation-alias-only")
        self.assertIn("started=1 staged=0 completed=1 boundary_pop=0", report)
        self.assertIn("no_authority=1 restore=1/0", report)
        self.assertIn("[DR-ACTIVATION-LIFETIME] verdict=INCONCLUSIVE", report)
        self.assertIn("[DR-ORDINARY-BOUNDARY] verdict=PASS call=0/0 return=0/0", report)

    def test_activation_owner_census_joins_unknown_producer_without_authority(self):
        for pair in range(4):
            report = self.run_case(f"activation-owner-evidence-{pair}")
            self.assertIn(
                "[DR-ACTIVATION-OWNER-CENSUS] verdict=PASS "
                "narrative_status=EVIDENCE_ONLY jsr=1/1 pc_relative_jsr=0/0 alternate=0 untracked=0 rejected=0/0 ",
                report,
            )
            self.assertIn("admitted=0/0 admission_rejected=0 activation=1/1 strict_top=1", report)
            self.assertIn("classified=1 continuation=1/0/0 producer_join=1", report)
            self.assertIn("producer=50012340", report)
            self.assertIn("census_authority=none admission_authority=pc-relative-jsr-exact boundary_mutation=0/0", report)
            self.assertIn("started=1 staged=0 completed=1 boundary_pop=0", report)
            self.assertIn("[DR-ORDINARY-BOUNDARY] verdict=PASS call=0/0 return=0/0", report)

    def test_activation_owner_census_rejects_broken_generic_grammar(self):
        report = self.run_case("activation-owner-broken-jsr")
        self.assertIn("jsr=0/1 pc_relative_jsr=0/0 alternate=0 untracked=0 rejected=1/0", report)
        self.assertIn("producer_join=0 producer_missing=0", report)
        self.assertNotIn("producer=50012340", report)

    def test_activation_owner_histogram_aggregates_beyond_sample_capacity(self):
        report = self.run_case("activation-owner-aggregate")
        self.assertIn("[DR-ACTIVATION-OWNER-CENSUS] verdict=PASS", report)
        self.assertIn("jsr=80/80 pc_relative_jsr=0/0 alternate=0 untracked=0 rejected=0/0", report)
        self.assertIn("activation=80/80", report)
        self.assertIn("strict_top=80 deeper=0 absent=0 multiple=0 classified=80", report)
        self.assertIn("continuation=80/0/0 producer_join=80", report)
        self.assertIn("samples=64 overflow=16 tuples=1/64 tuple_hits=80 tuple_overflow=0", report)
        self.assertIn("[DR-ACTIVATION-OWNER-TUPLE] index=0 hits=80 push_site=2", report)
        self.assertIn("engine=0/1 authority=none", report)

    def test_activation_owner_pc_relative_jsr_receipt_joins_across_both_engines(self):
        for pair in range(8):
            report = self.run_case(f"activation-owner-pc-jsr-matrix-{pair}")
            self.assertIn("[DR-ACTIVATION-OWNER-CENSUS] verdict=PASS", report)
            self.assertIn("jsr=0/0 pc_relative_jsr=1/1 alternate=0 untracked=0 rejected=0/0", report)
            self.assertIn("admitted=1/1 admission_rejected=0 activation=1/1", report)
            self.assertIn("strict_top=1", report)
            self.assertIn("producer_join=1 producer_missing=0", report)
            cursor = 0x50042A2C if pair & 4 else 0x5004219E
            self.assertIn(
                f"push_site=1 producer_known=1 route=pc-relative-jsr producer={cursor:08x}",
                report,
            )
            self.assertIn(f"continuation={cursor + 2:08x}", report)
            self.assertIn("census_authority=none admission_authority=pc-relative-jsr-exact boundary_mutation=1/1", report)
            self.assertIn("started=1 staged=1 completed=1 boundary_pop=1", report)
            self.assertIn("[DR-ORDINARY-BOUNDARY] verdict=PASS call=1/1 return=1/1", report)

    def test_activation_owner_pc_relative_jsr_all_interpreter_ancestry(self):
        report = self.run_case("activation-owner-pc-jsr-all-interp")
        self.assertIn(
            "[DR-STACK-TRANSITION] verdict=PASS identity=v02.27-exact "
            "jit_live=0 interp_live=",
            report,
        )
        self.assertIn(
            "[DR-EXCEPTION-BOUNDARY] verdict=PASS committed=1/1 "
            "retained=1/8 engine=0/0/0/1",
            report,
        )
        self.assertIn("[DR-ACTIVATION-OWNER-CENSUS] verdict=PASS", report)
        self.assertIn(
            "pc_relative_jsr=1/1 alternate=0 untracked=0 rejected=0/0",
            report,
        )
        self.assertIn(
            "admitted=1/1 admission_rejected=0 activation=1/1",
            report,
        )
        self.assertIn(
            "push_site=1 producer_known=1 route=pc-relative-jsr "
            "producer=5004219e",
            report,
        )
        self.assertIn("continuation=500421a0", report)
        self.assertIn("engine=1/1 authority=none", report)
        self.assertIn(
            "census_authority=none admission_authority=pc-relative-jsr-exact "
            "boundary_mutation=1/1",
            report,
        )
        self.assertIn("[DR-ACTIVATION-LIFETIME] verdict=PASS", report)
        self.assertIn(
            "started=1 staged=1 completed=1 boundary_pop=1 "
            "engine=0/0/0/1",
            report,
        )
        self.assertIn(
            "[DR-ORDINARY-BOUNDARY] verdict=PASS call=1/1 return=1/1",
            report,
        )

    def test_activation_owner_pc_relative_jsr_malformed_and_missing_producer_do_not_join(self):
        malformed = self.run_case("activation-owner-pc-jsr-malformed")
        self.assertIn("pc_relative_jsr=0/0 alternate=0 untracked=0 rejected=0/1", malformed)
        self.assertIn("producer_join=0 producer_missing=1", malformed)
        self.assertIn("producer_known=0 route=none producer=00000000", malformed)
        missing = self.run_case("activation-owner-pc-jsr-no-producer")
        self.assertIn("pc_relative_jsr=0/0 alternate=0 untracked=0 rejected=0/0", missing)
        self.assertIn("producer_join=0 producer_missing=1", missing)

    def test_activation_owner_pc_relative_jsr_hook_exports_only_pre_r24(self):
        report = self.run_case("activation-owner-pc-jsr-hook")
        self.assertIn("[PC-RELATIVE-JSR-EVIDENCE-HOOK] site=1 exact=1 operands=24/-1/-1", report)

    def test_pc_relative_jsr_non_call_prelude_is_an_alternate_not_reject(self):
        report = self.run_case("activation-owner-pc-jsr-alternate")
        self.assertIn("pc_relative_jsr=0/1 alternate=1 untracked=0 rejected=0/0", report)
        self.assertIn("pending_shutdown=0/0", report)

    def test_pc_relative_jsr_admission_fails_closed_without_exact_authority(self):
        root = self.run_case("activation-owner-pc-jsr-known-root")
        self.assertIn("admitted=0/0 admission_rejected=0", root)
        self.assertIn("call=0/0 return=0/0", root)
        wrong = self.run_case("activation-owner-pc-jsr-wrong-continuation")
        self.assertIn("pc_relative_jsr=0/1 alternate=1 untracked=0 rejected=0/0", wrong)
        self.assertIn("admitted=0/0 admission_rejected=0", wrong)
        self.assertIn("call=0/0 return=0/0", wrong)
        engine = self.run_case("activation-owner-pc-jsr-engine-loss")
        self.assertIn("admitted=0/1 admission_rejected=1", engine)
        self.assertIn("call=0/1 return=0/0", engine)
        incomplete = self.run_case("activation-owner-pc-jsr-incomplete")
        self.assertIn("admitted=0/1 admission_rejected=1", incomplete)
        self.assertIn("call=0/1 return=0/0", incomplete)
        stale = self.run_case("activation-owner-pc-jsr-stale-epoch")
        self.assertIn("pc_relative_jsr=0/1", stale)
        self.assertIn("alternate=0 untracked=1 rejected=0/0", stale)
        self.assertIn("admitted=0/0 admission_rejected=0", stale)
        self.assertIn("call=0/0 return=0/0", stale)

    def test_inner_activation_exact_load_retries_preserve_one_transaction(self):
        report = self.run_case("activation-retries")
        self.assertIn("[DR-ACTIVATION-LIFETIME] verdict=PASS", report)
        self.assertIn("started=1 staged=1 completed=1", report)
        self.assertIn("retries=3", report)
        self.assertIn("return=1/1", report)

    def test_exact_ordinary_jsr_fails_closed_on_compound_and_bank_loss(self):
        for case, marker in (
            ("ordinary-jsr-wrong-target", "wrong_value=1"),
            ("ordinary-jsr-wrong-continuation", "wrong_value=1"),
            ("ordinary-jsr-unknown-bank", "unknown_bank=1"),
            ("ordinary-jsr-pending", "pending_shutdown=1"),
        ):
            report = self.run_case(case)
            self.assertIn("verdict=INCONCLUSIVE", report)
            self.assertIn(marker, report)

    def test_authoritative_ordinary_jsr_return_is_strict_lifo(self):
        report = self.run_case("ordinary-jsr-wrong-successor")
        self.assertIn("armed=2 completed=2", report)
        self.assertIn("overlap=1", report)
        self.assertIn("verdict=INCONCLUSIVE", report)

    def test_rte_correlation_is_bounded_and_authority_is_separate(self):
        retained = self.run_case("rte-retained-top")
        self.assertIn("[DR-RTE-CORRELATION] verdict=PASS", retained)
        self.assertIn("opened=0/1/0 completed=0/1/0", retained)
        self.assertIn("engine=1/0/0/0", retained)
        self.assertIn("retention=RETAINED_TOP", retained)
        self.assertIn("authority=none boundary_pop=0", retained)
        self.assertIn("rte_boundary_pop=1", retained)
        self.assertIn("depth=0 pending=0", retained)
        unretained = self.run_case("rte-unretained")
        self.assertIn("opened=1/0/0 completed=1/0/0", unretained)
        self.assertIn("retention=UNRETAINED", unretained)
        self.assertIn("signature=0f7f", unretained)
        direct = self.run_case("rte-direct-c6a4")
        self.assertIn("prelude=0/0 opened=1/0/0 completed=1/0/0", direct)
        self.assertIn("orphan=0", direct)
        self.assertIn("retention=UNRETAINED", direct)
        self.assertIn("signature=077f", direct)
        non_top = self.run_case("rte-retained-non-top")
        self.assertIn("opened=0/0/1", non_top)
        self.assertIn("rte_boundary_rejected=1", non_top)

    def test_authoritative_rte_short_transaction_retries_and_fails_closed(self):
        retry = self.run_case("rte-boundary-retry")
        self.assertIn("[DR-EXCEPTION-LIFETIME] verdict=PASS", retry)
        self.assertIn("rte_boundary_pop=1 rte_boundary_stage=1", retry)
        self.assertIn("rte_boundary_rejected=0 rte_boundary_retry=1", retry)

        for case in ("rte-boundary-cross-engine",
                     "rte-boundary-wrong-close-opcode",
                     "rte-target-mismatch",
                     "rte-retained-non-top"):
            report = self.run_case(case)
            self.assertIn("[DR-EXCEPTION-LIFETIME] verdict=INCONCLUSIVE", report)
            self.assertIn("rte_boundary_pop=0", report)
            self.assertIn("rte_boundary_rejected=1", report)

        alternate = self.run_case("rte-format0-0e7d")
        self.assertIn("rte_boundary_pop=0 rte_boundary_stage=0", alternate)

    def test_retained_exception_uses_bank_authority_not_cursor_epoch(self):
        cursor = self.run_case("rte-retained-survives-cursor")
        self.assertIn("state=VALID serial=2 opens=1 rotations=1", cursor)
        self.assertIn("current=2 known=1 refs=0/1/0", cursor)
        self.assertIn("opened=0/1/0 completed=0/1/0", cursor)
        self.assertIn("retention=RETAINED_TOP", cursor)
        owner = self.run_case("rte-retained-loses-owner")
        self.assertIn("state=INVALID", owner)
        self.assertIn("current=0 known=0", owner)
        self.assertIn("opened=1/0/0 completed=1/0/0", owner)
        self.assertIn("retention=UNRETAINED", owner)

    def test_context_receipt_restores_typed_bank_in_both_engines_and_is_reusable(self):
        jit = self.run_case("context-receipt-jit")
        self.assertIn(
            "[DR-HOST-REENTRY] verdict=INCONCLUSIVE depth=0 entered=0 "
            "committed=0 exited=0",
            jit,
        )
        self.assertIn("[DR-CONTEXT-RECEIPT] verdict=PASS retained=1/8 save=1/1 restore=2/2", jit)
        self.assertIn("boundary=3/3 rejected=0", jit)
        self.assertIn("engine=1/0/2/0", jit)
        self.assertIn("current=2 known=1 refs=0/1/0", jit)
        interp = self.run_case("context-receipt-interp")
        self.assertIn("save=1/1 restore=1/1 engine=0/1/0/1", interp)
        self.assertIn("boundary=2/2 rejected=0", interp)
        self.assertIn("current=2 known=1 refs=0/1/0", interp)

    def test_context_receipt_report_fields_are_not_shifted(self):
        report = self.run_case("context-receipt-overlap")
        self.assertIn(
            "overlap=1 capacity=0 version_mismatch=0 context_mismatch=0 "
            "pending_shutdown=0 boundary=0/1 rejected=0",
            report,
        )

    def test_context_receipt_latest_same_key_version_supersedes(self):
        report = self.run_case("context-receipt-supersede")
        self.assertIn("retained=1/8 save=2/2 restore=1/1", report)
        self.assertIn("superseded=1", report)
        self.assertIn("engine=1/1/0/1", report)

    def test_context_restore_rotates_outgoing_cursor_correlations(self):
        report = self.run_case("context-receipt-cancels-correlation")
        self.assertIn("state=VALID serial=2 opens=1 rotations=1", report)
        self.assertIn("censored_rotation=1/0", report)
        self.assertIn("top=0/0/0/0", report)
        self.assertIn("current=2 known=1 refs=0/1/0", report)

    def test_context_restore_never_revives_exception_retired_by_prior_failure(self):
        report = self.run_case("context-receipt-no-revive")
        self.assertIn("state=INVALID", report)
        self.assertIn("current=0 known=0 refs=0/1/0", report)
        self.assertIn("poisons=", report)
        self.assertIn("retention=UNRETAINED", report)
        self.assertNotIn("retention=RETAINED_TOP", report)

    def test_context_receipt_restore_failures_revoke_live_bank(self):
        for case, marker in (("context-receipt-missing", "missing=1"),):
            report = self.run_case(case)
            self.assertIn("[DR-CONTEXT-RECEIPT] verdict=INCONCLUSIVE", report)
            self.assertIn(marker, report)
            self.assertIn("[DR-CURRENT-BANK] verdict=INCONCLUSIVE current=0 known=0", report)
            self.assertIn("[DR-STACK-EPOCH] verdict=INCONCLUSIVE state=SUSPENDED", report)
        cross = self.run_case("context-receipt-cross-engine")
        self.assertIn("engine_mismatch=1", cross)
        self.assertIn("[DR-STACK-EPOCH] verdict=INCONCLUSIVE state=INVALID", cross)
        drift = self.run_case("context-receipt-wrong-result")
        self.assertIn("version_mismatch=1", drift)
        self.assertIn("[DR-STACK-EPOCH] verdict=INCONCLUSIVE state=INVALID", drift)
        wrong = self.run_case("context-receipt-wrong-result")
        self.assertIn("retention=UNRETAINED", wrong)
        self.assertNotIn("retention=RETAINED_TOP", wrong)

    def test_inactive_direct_handle_reject_does_not_revoke_rac_receipt(self):
        report = self.run_case("context-direct-reject-keeps-rac")
        self.assertIn("version_mismatch=0 context_mismatch=1", report)
        self.assertIn("typed_save=2 untyped_save=0 typed_restore=2", report)
        self.assertIn("poisons=0", report)
        self.assertIn("active_key=1fdff100", report)
        self.assertIn(
            "[DR-RAC-FIRST-CONTEXT-MISMATCH] pc=6806e1a4 opcode=807f0710 "
            "engine=0 incarnation=1 child=0/1 scoped_active=-1 "
            "typed=1fdff100 active=00000000 direct=68fff400/1 "
            "parent=00000000/0 chronology=1 authority=diagnostic-only",
            report,
        )
        self.assertIn(
            "[DR-RAC-FIRST-CONTEXT-MILESTONE] index=0 pc=6806e194 "
            "engine=0 key=68fff400 step=1 slot=0 authority=diagnostic-only",
            report,
        )

    def test_exact_nk_context_transfer_restores_typed_authority_in_both_engines(self):
        for case, engine in (("nk-context-jit", "1/0/0/0/1/0/0/0"),
                             ("nk-context-interp", "0/0/0/1/0/0/0/1")):
            report = self.run_case(case)
            self.assertIn("[DR-NK-CONTEXT-TRANSFER] verdict=PASS", report)
            self.assertIn("raw=1/1/1/1/1/1 retained=1/8 save=1/1 restore=1/1", report)
            self.assertIn("engine=" + engine, report)
            self.assertIn("ewa=1fdfe000", report)
            self.assertIn("typed_save=1 untyped_save=0 typed_restore=1", report)
            self.assertIn("authority=typed-keyed transition_commit=2", report)
            self.assertIn(
                "sequence=00f12b68(1fdfe000,00000000)>"
                "00f12b6c(68fff400,103ffe60)>"
                "00f12b70(68fff400,00000000)>"
                "00f12c38(68fff400,00000000)>"
                "00f12c40(1fdfe000,103ffe60)>"
                "00f12c44(00000000,00000000)",
                report,
            )

    def test_exact_nk_context_hook_coverage_has_no_broad_nk_range(self):
        report = self.run_case("nk-context-sites")
        self.assertIn("[NK-CONTEXT-SITES] 1 1 1 1 1 1", report)
        self.assertIn("neighbors=0/0 blocks=1/0/1", report)
        self.assertIn("speculative=0/0/0/0", report)
        cpu = (ROOT / "src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp").read_text()
        jit = (ROOT / "src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp").read_text()
        self.assertIn("ns_dr_stack_transition_block_has_site", cpu)
        self.assertIn("ns_dr_stack_transition_is_site(cur_pc)", jit)

    def test_host_reentry_api_is_typed_nested_and_fail_closed(self):
        positive = self.run_case("host-reentry-positive")
        self.assertIn("[HOST-API] token=1 commit=1 exit=1", positive)
        self.assertIn("[DR-HOST-REENTRY] verdict=PASS depth=0 entered=1 committed=1 exited=1", positive)

        nested = self.run_case("host-reentry-nested")
        self.assertIn("outer=1/1 inner=1/1 exits=1/1", nested)
        self.assertIn("depth=0 entered=2 committed=2 exited=2 nested=1", nested)

        child = self.run_case("host-reentry-balanced-child")
        self.assertIn("token=1 commit=1 child=1/1/1 exit=1", child)
        self.assertIn("depth=0 entered=2 committed=2 exited=2 nested=1", child)

        stale = self.run_case("host-reentry-stale")
        self.assertIn("[HOST-API] stale=0", stale)
        self.assertIn("depth=0 entered=1 committed=0 exited=0", stale)
        self.assertIn("stale=1", stale)

        wrong = self.run_case("host-reentry-wrong-owner")
        self.assertIn("commit=1 exit=0", wrong)
        self.assertIn("wrong_owner=1", wrong)

        absent = self.run_case("host-reentry-no-authority")
        self.assertIn("[HOST-API] token=0", absent)
        self.assertIn("no_authority=1", absent)

        missing = self.run_case("host-reentry-no-exec-return")
        self.assertIn("commit=1 exit=0", missing)
        self.assertIn("missing_exec_return=1 censored=1", missing)
        self.assertIn("boundary_censors=1", missing)

        absent = self.run_case("host-reentry-no-authority")
        self.assertIn("no_authority=1", absent)
        self.assertIn(
            "epoch_invalid=1 bank_unknown=0 bank_ref_unknown=0 "
            "stack_authority_missing=0 stream_unknown=0 owner_mismatch=0 "
            "generation_mismatch=0 stack_mismatch=0",
            absent,
        )

        staged = self.run_case("host-reentry-staged-shutdown")
        self.assertIn("[HOST-API] staged=1", staged)
        self.assertIn("entered=1 committed=0 exited=0", staged)
        self.assertIn("pending=1", staged)
        self.assertIn("pending_shutdown=1", staged)

    def test_mixed_context_cell_evidence_is_exact_and_non_authoritative(self):
        terminal = self.run_case("mixed-context-evidence-terminal")
        self.assertIn(
            "[DR-MIXED-CONTEXT-EVIDENCE] verdict=PASS started=1 "
            "terminal=1 redispatch=0 cycles=0 wrong_order=0 "
            "wrong_opcode=0 engine_mismatch=0 cell_mismatch=0 "
            "excluded=0 context_receipt_loss=0 ambiguity=0 overflow=0 untracked=0 "
            "pending_shutdown=0",
            terminal,
        )
        self.assertIn(
            "static_grammar=verified authority=none "
            "boundary_mutation=0 numeric_mint=0",
            terminal,
        )
        self.assertIn(
            "[DR-ORDINARY-BOUNDARY] verdict=PASS call=0/0 return=0/0",
            terminal,
        )

        redispatch = self.run_case("mixed-context-evidence-redispatch")
        self.assertIn(
            "verdict=PASS started=1 terminal=1 redispatch=1 cycles=1",
            redispatch,
        )

        self.assertIn(
            "[DR-MIXED-CONTEXT-SITE] pc=6806e8c4 exact=1 "
            "opcode_mismatch=0 raw=1 opcode_tuple_overflow=0 authority=none",
            terminal,
        )
        transferred = self.run_case("mixed-context-evidence-transferred")
        self.assertIn("verdict=PASS started=1 terminal=1", transferred)
        self.assertIn("cell_mismatch=0 excluded=0 context_receipt_loss=0", transferred)
        self.assertIn(
            "[DR-MIXED-CONTEXT-TRANSFER] epoch=0 incarnation=0 bank=1",
            transferred,
        )
        self.assertIn("stack=1", transferred)
        self.assertIn("authority=none boundary_mutation=0 numeric_mint=0", transferred)
        self.assertIn(
            "[DR-ORDINARY-BOUNDARY] verdict=PASS call=0/0 return=0/0",
            transferred,
        )
        latched = self.run_case("mixed-context-evidence-latched-join")
        self.assertIn("verdict=PASS started=1 terminal=1", latched)
        self.assertIn("context_receipt_loss=0", latched)
        self.assertIn("superseded=1", latched)
        excluded = self.run_case("mixed-context-evidence-untyped-exclusion")
        self.assertIn("started=1 terminal=0", excluded)
        self.assertIn("excluded=1 context_receipt_loss=0", excluded)
        self.assertIn("pending_shutdown=0", excluded)
        self.assertIn(
            "[DR-MIXED-CONTEXT-EXCLUSION] missing_receipt=1 no_active=0 "
            "untyped=0 zero_version=0 wrong_key=0 receipt_loss=0 "
            "accounted=1/1 balanced=1 gap=0 "
            "authority=none boundary_mutation=0",
            excluded,
        )
        cross = self.run_case("mixed-context-evidence-cross-engine")
        self.assertIn("verdict=INCONCLUSIVE started=1 terminal=0", cross)
        self.assertIn("engine_mismatch=1", cross)

        wrong = self.run_case("mixed-context-evidence-wrong-opcode")
        self.assertIn("verdict=INCONCLUSIVE started=0 terminal=0", wrong)
        self.assertIn("wrong_opcode=1", wrong)
        self.assertIn(
            "[DR-MIXED-CONTEXT-SITE] pc=6806e14c exact=0 "
            "opcode_mismatch=1 raw=1 opcode_tuple_overflow=0 authority=none",
            wrong,
        )
        self.assertIn(
            "[DR-MIXED-CONTEXT-OPCODE] pc=6806e14c observed=60000000 "
            "hits=1 accepted=0 authority=none",
            wrong,
        )

        order = self.run_case("mixed-context-evidence-wrong-order")
        self.assertIn("verdict=INCONCLUSIVE started=0 terminal=0", order)
        self.assertIn("untracked=2", order)

        interleaved = self.run_case("mixed-context-evidence-interleaved")
        self.assertIn("verdict=PASS started=2 terminal=2", interleaved)
        self.assertIn("ambiguity=0 overflow=0 untracked=0", interleaved)

        nested = self.run_case("mixed-context-evidence-nested")
        self.assertIn("verdict=PASS started=2 terminal=2", nested)
        self.assertIn("ambiguity=0 overflow=0 untracked=0", nested)
        self.assertIn(
            "[DR-MIXED-CONTEXT-SITE] pc=6806e14c exact=2 "
            "opcode_mismatch=0 raw=2 opcode_tuple_overflow=0 authority=none",
            nested,
        )

        capacity = self.run_case("mixed-context-evidence-capacity")
        self.assertIn("started=64 terminal=0", capacity)
        self.assertIn("overflow=1 untracked=0 pending_shutdown=64", capacity)
        self.assertIn(
            "[DR-MIXED-CONTEXT-PENDING] step=1 hits=64 authority=none",
            capacity,
        )
        self.assertIn("accounted=64/64 balanced=1 gap=0", capacity)

    def test_mixed_context_evidence_hooks_export_only_opcode_operands(self):
        source = (ROOT / "src/machine/nk_dr_boundary_observer.cpp").read_text()
        self.assertIn("case 0x6806e14cu:", source)
        self.assertIn("case 0x6806e25cu:", source)
        self.assertIn("{ a = 24; b = 5; }", source)
        self.assertIn("pc == 0x6806e190u) { a = 3; b = 1; }", source)
        self.assertIn("r->context_key=opa;", source)
        self.assertIn("static_grammar=verified authority=none", source)
        self.assertIn("boundary_mutation=0 numeric_mint=0", source)

    def test_execute68k_witness_requires_exact_active_sentinel_and_restored_exit(self):
        glue = (ROOT / "src/kpx_cpu/sheepshaver_glue.cpp").read_text()
        bridge = glue.index("case M68K_EXEC_RETURN:")
        unwind = glue.index("spcflags().set(SPCFLAG_CPU_EXEC_RETURN);", bridge)
        witness = glue.index("host_reentry_exec_return_witness_ = true;", bridge)
        self.assertLess(witness, unwind)
        guard = glue[bridge:witness]
        self.assertIn("fault_pc == XLM_EXEC_RETURN_OPCODE", guard)
        self.assertIn("host_reentry_active_token_", guard)

        setup = glue.index("uint64_t host_reentry_token = ns_dr_host_reentry_enter();")
        nested = glue.index("execute(gpr(29));", setup)
        active = glue.index("host_reentry_active_token_ = host_reentry_token;", setup)
        snapshot = glue.index("const bool authenticated_exec_return =", nested)
        restore = glue.index("set_cr(saved_cr);", snapshot)
        exit_call = glue.index("ns_dr_host_reentry_exit(host_reentry_token,", restore)
        self.assertLess(active, nested)
        self.assertLess(nested, snapshot)
        self.assertLess(restore, exit_call)

    def test_exact_nk_context_transfer_retries_without_duplicate_commit(self):
        report = self.run_case("nk-context-retry")
        self.assertIn("raw=2/2/1/0/0/0", report)
        self.assertIn("save=1/1 restore=0/0", report)
        self.assertIn("retries=2", report)
        self.assertIn("transition_commit=1 transition_stage=1 transition_rejected=0", report)
        self.assertIn("verdict=PASS", report)

    def test_exact_nk_context_transfer_fails_closed(self):
        for case, marker in (
            ("nk-context-cross-engine", "engine_mismatch=1"),
            ("nk-context-wrong-opcode", "wrong_opcode=1"),
            ("nk-context-wrong-order", "wrong_order=1"),
            ("nk-context-wrong-key", "wrong_value=1"),
            ("nk-context-overlap", "overlap=1"),
            ("nk-context-pending", "pending_shutdown=1"),
            ("nk-context-skip", "wrong_order=1"),
        ):
            report = self.run_case(case)
            self.assertIn("[DR-NK-CONTEXT-TRANSFER] verdict=INCONCLUSIVE", report)
            self.assertIn(marker, report)
            self.assertIn("authority=typed-keyed", report)

        changed = self.run_case("nk-context-wrong-value")
        self.assertIn("[DR-NK-CONTEXT-TRANSFER] verdict=INCONCLUSIVE", changed)
        self.assertIn("wrong_value=1", changed)
        self.assertIn("value_match=0 value_changed=1", changed)
        self.assertIn("state=INVALID", changed)
        self.assertIn("retained=0/8", changed)

    def test_exact_nk_context_alternation_preserves_only_typed_a(self):
        report = self.run_case("nk-context-alternating")
        self.assertIn("retained=1/8 save=2/2 restore=2/2", report)
        self.assertIn("missing=1", report)
        self.assertIn("typed_save=1 untyped_save=1 typed_restore=1 suspended_restore=1", report)
        self.assertIn("typed_key=00010000 active_key=00010000", report)
        self.assertIn("evidence_key=00010000", report)
        self.assertIn("evidence_restore=2 evidence_save=2", report)
        self.assertIn("authority=typed-keyed transition_commit=2", report)
        self.assertIn("state=VALID", report)
        self.assertIn("current=2 known=1", report)

    def test_exact_nk_context_single_receipt_reuses_bounded_capacity(self):
        report = self.run_case("nk-context-reuse-capacity")
        self.assertIn("retained=1/8 save=9/9 restore=9/9", report)
        self.assertIn("capacity=0", report)
        self.assertIn("typed_save=9 untyped_save=0 typed_restore=9", report)

    def test_exact_nk_context_preserves_retained_exception_for_a(self):
        report = self.run_case("nk-context-retained-exception")
        self.assertIn("typed_save=1 untyped_save=1 typed_restore=1 suspended_restore=1", report)
        self.assertIn("bind=1 retention=1 shadow=0 foreign=0", report)
        self.assertIn("retention=RETAINED_TOP", report)
        self.assertIn("opened=0/1/0 completed=0/1/0", report)
        self.assertIn("depth=0 pending=0", report)
        self.assertIn("rte_boundary_pop=1", report)
        self.assertIn("transition_commit=2 transition_stage=2 transition_rejected=0", report)

    def test_initial_context_binding_rejects_malformed_and_foreign_evidence(self):
        malformed = self.run_case("nk-context-bind-malformed")
        self.assertIn("wrong_value=1", malformed)
        self.assertIn("bind=0 retention=0 shadow=0 foreign=0", malformed)
        self.assertIn("poisons=1", malformed)

        foreign = self.run_case("nk-context-bind-foreign")
        self.assertIn("bind=1 retention=0 shadow=0 foreign=0", foreign)
        self.assertIn("boundary_mismatch=0", foreign)
        self.assertIn("poisons=1", foreign)
        self.assertIn("typed_key=00010000", foreign)

        mixed = self.run_case("nk-context-bind-mixed-evidence")
        self.assertIn("typed_save=1", mixed)
        self.assertIn("typed_key=00010000", mixed)
        self.assertIn("evidence_key=00020000", mixed)
        self.assertIn("bind=1 retention=1 shadow=0 foreign=0", mixed)
        self.assertIn("poisons=0", mixed)

    def test_second_typed_context_globally_revokes_a_exception(self):
        report = self.run_case("nk-context-second-key")
        self.assertIn("second_key=1", report)
        self.assertIn("poisons=1", report)
        self.assertIn("retained=0/8", report)
        self.assertIn("state=INVALID", report)
        self.assertIn("retention=UNRETAINED", report)
        self.assertNotIn("retention=RETAINED_TOP", report)

    def test_untyped_context_does_not_grant_or_revoke_foreign_authority(self):
        report = self.run_case("nk-context-unknown-overwrite")
        self.assertIn("retained=1/8 save=2/2 restore=2/2", report)
        self.assertIn("typed_save=1 untyped_save=1 typed_restore=0 suspended_restore=2", report)
        self.assertIn("typed_key=00010000 active_key=00000000", report)
        self.assertIn("evidence_key=00020000", report)
        self.assertIn("revoked=0", report)
        self.assertIn("state=SUSPENDED", report)
        self.assertIn("current=0 known=0", report)

    def test_restore_evidence_survives_different_untyped_save_key(self):
        report = self.run_case("nk-context-restore-a-save-b")
        self.assertIn("evidence_key=00010000 evidence_incarnation=1", report)
        self.assertIn("evidence_restore=1 evidence_save=1", report)
        self.assertIn("wrong_value=0", report)
        self.assertIn("poisons=0", report)
        self.assertIn("state=SUSPENDED", report)

    def test_boundary_top_drift_poison_rejects_stale_restore(self):
        report = self.run_case("nk-context-boundary-drift")
        self.assertIn("boundary_mismatch=1", report)
        self.assertIn("poisons=1", report)
        self.assertIn("retained=0/8", report)

    def test_scoped_rac_child_lineage_preserves_canonical_parent(self):
        report = self.run_case("nk-context-scoped-child")
        self.assertIn(
            "[DR-RAC-CHILD-LINEAGE] started=1 child_restore=1 child_save=1 "
            "parent_restore=1 consumed=1 rejected=0 ambiguity=0 overflow=0",
            report,
        )
        self.assertIn("canonical_key=1fdff100", report)
        self.assertIn("second_key=0", report)
        self.assertIn("state=VALID", report)

    def test_rfi_commit_is_a_bounded_scoped_authority_input(self):
        report = self.run_case("nk-context-rfi-census")
        self.assertIn(
            "[DR-RAC-RFI-RETURN] observed=3 nested=2 retained=1 "
            "joined=1 censored=0 replay=0 mismatch=0 pending=0 "
        "preload_continuity=1/0 loaded=1/0 direct_r1=00009000 "
        "rfi_r1=00008800 loaded_r1=00009000 first=6806e1a0/6806e1a0 "
        "key=68fff400 authority=scoped-route-input rfi_r1_numeric_mint=0 "
        "direct_boundary_mutation=0",
            report,
        )
        self.assertIn("child_restore=1 child_save=0", report)
        self.assertIn("canonical_key=1fdff100 one_way=1", report)
        self.assertIn("active_key=00000000", report)
        interp = self.run_case("nk-context-rfi-census-interp")
        self.assertIn("nested=2 retained=1 joined=1 censored=0 replay=0 mismatch=0", interp)
        self.assertIn("canonical_key=1fdff100 one_way=1", interp)

        censored = self.run_case("nk-context-rfi-censored")
        self.assertIn(
            "observed=1 nested=0 retained=1 joined=0 censored=1 "
            "replay=0 mismatch=1 pending=0",
            censored,
        )
        mismatch = self.run_case("nk-context-rfi-mismatch")
        self.assertIn(
            "observed=2 nested=0 retained=1 joined=0 censored=1 "
            "replay=1 mismatch=1 pending=0",
            mismatch,
        )
        first_bad = self.run_case("nk-context-rfi-first-mismatch")
        self.assertIn(
            "observed=2 nested=1 retained=1 joined=1 censored=0 replay=0 mismatch=0",
            first_bad,
        )
        self.assertIn("canonical_key=1fdff100 one_way=1", first_bad)
        wrong_lr = self.run_case("nk-context-rfi-wrong-lr")
        self.assertIn(
            "observed=2 nested=0 retained=0 joined=0 censored=0 replay=2 mismatch=1",
            wrong_lr,
        )
        self.assertIn("canonical_key=1fdff100 one_way=0", wrong_lr)
        value_bad = self.run_case("nk-context-rfi-value-mismatch")
        self.assertIn(
            "[DR-RAC-ONE-WAY-FIRST-FAILURE] reason=00000200 "
            "r1=00009000/00008ffc slot=0 key=68fff400 version=1/1 "
            "incarnation=1",
            value_bad,
        )
        self.assertIn("rfi=6806e1a0/6806e1a0 rfi_r1=00008800 "
                      "authority=diagnostic-only", value_bad)
        self.assertIn("canonical_key=1fdff100 one_way=0", value_bad)
        preload_bad = self.run_case("nk-context-rfi-preload-mismatch")
        self.assertIn("joined=0 censored=0 replay=1 mismatch=1", preload_bad)
        self.assertIn("preload_continuity=0/1 loaded=0/0", preload_bad)
        self.assertIn("canonical_key=1fdff100 one_way=0", preload_bad)
        self.assertIn(
            "[DR-RAC-SCHEDULER-SAVE] started=1 stored=1 sealed=1 retries=0 "
            "rejected=0 pending=0 first=68fff400/00009000 engine=0 child=0 "
            "version=1 incarnation=1 authority=scoped-input boundary_stage=0 "
            "boundary_commit=0 numeric_mint=0 direct_boundary_mutation=0",
            report,
        )

    def test_rfi_census_uses_semantic_post_commit_hook_only(self):
        source = (ROOT / "src/kpx_cpu/src/cpu/ppc/ppc-execute.cpp").read_text()
        call = "ns_dr_rac_rfi_committed(ext_rfi_pc,rfi_srr0,rfi_lr,rfi_r1);"
        self.assertIn("if (ext_rfi_pc && cur_pc == ext_rfi_pc)", source)
        self.assertIn(call, source)
        self.assertGreater(source.index(call), source.index("pc() = new_pc;"))
        observer = (ROOT / "src/machine/nk_dr_boundary_observer.cpp").read_text()
        self.assertIn("authority=scoped-route-input rfi_r1_numeric_mint=0", observer)

    def test_all_committed_rfi_census_is_bounded_evidence_only(self):
        inactive = self.run_case("nk-context-all-rfi-inactive")
        self.assertIn(
            "[DR-RAC-RFI-CANDIDATE-CENSUS] observed=0 known_source=0 "
            "other_source=0 target_e1a0=0 wrong_target=0 lr_e1a0=0 "
            "wrong_lr=0 tuples=0/8 overflow=0 authority=none",
            inactive,
        )
        unsealed = self.run_case("nk-context-all-rfi-unsealed")
        self.assertIn("observed=0 known_source=0 other_source=0", unsealed)
        self.assertIn("one_way=0", unsealed)
        self.assertIn("[DR-RAC-RFI-RETURN] observed=0", unsealed)

        known = self.run_case("nk-context-all-rfi-known")
        self.assertIn(
            "observed=2 known_source=2 other_source=0 target_e1a0=2 "
            "wrong_target=0 lr_e1a0=2 wrong_lr=0 tuples=1/8 overflow=0 "
            "authority=none boundary_stage=0 boundary_commit=0 "
            "receipt_mutation=0 numeric_mint=0",
            known,
        )
        self.assertIn(
            "source=00f24524 target=6806e1a0 lr=6806e1a0 "
            "first_r1=00008800 first_key=68fff400 first_child=0 "
            "first_engine=0/0 first_version=1 first_incarnation=1 count=2 "
            "r1_changed=1 lineage_changed=0 authority=none",
            known,
        )
        self.assertIn("retained=1 joined=1", known)
        self.assertIn("canonical_key=1fdff100 one_way=1", known)

        distinct = self.run_case("nk-context-all-rfi-distinct")
        self.assertIn(
            "observed=1 known_source=0 other_source=1 target_e1a0=1 "
            "wrong_target=0 lr_e1a0=1 wrong_lr=0 tuples=1/8 overflow=0",
            distinct,
        )
        self.assertIn(
            "source=00f24600 target=6806e1a0 lr=6806e1a0 "
            "first_r1=00008810 first_key=68fff400",
            distinct,
        )
        self.assertIn("[DR-RAC-RFI-RETURN] observed=0", distinct)
        self.assertIn("one_way=0", distinct)

        overflow = self.run_case("nk-context-all-rfi-overflow")
        self.assertIn(
            "observed=9 known_source=0 other_source=9 target_e1a0=0 "
            "wrong_target=9 lr_e1a0=9 wrong_lr=0 tuples=8/8 overflow=1",
            overflow,
        )
        self.assertEqual(overflow.count("[DR-RAC-RFI-CANDIDATE] index="), 8)
        self.assertIn("[DR-RAC-RFI-RETURN] observed=0", overflow)
        self.assertIn("one_way=0", overflow)

    def test_all_rfi_census_source_ordering_and_no_mutation_firewall(self):
        execute = (ROOT / "src/kpx_cpu/src/cpu/ppc/ppc-execute.cpp").read_text()
        census_call = "ns_dr_rac_rfi_census_committed(cur_pc,new_pc,rfi_lr,rfi_r1);"
        authority_call = "ns_dr_rac_rfi_committed(ext_rfi_pc,rfi_srr0,rfi_lr,rfi_r1);"
        self.assertIn(census_call, execute)
        self.assertIn(authority_call, execute)
        self.assertGreater(execute.index(census_call), execute.index("pc() = new_pc;"))
        self.assertLess(execute.index(census_call), execute.index(authority_call))
        guard = "if (ext_rfi_pc && cur_pc == ext_rfi_pc)"
        self.assertLess(execute.index(census_call), execute.index(guard))
        self.assertLess(execute.index(guard), execute.index(authority_call))
        self.assertLess(
            execute.index(census_call),
            execute.index("represent_msr_irq(old_msr, new_msr, MsrIrqSite::rfi)", execute.index(census_call)),
        )

        observer = (ROOT / "src/machine/nk_dr_boundary_observer.cpp").read_text()
        body = observer.split(
            'extern "C" void ns_dr_rac_rfi_census_committed', 1
        )[1].split(
            'extern "C" void ns_dr_stack_transition_instruction', 1
        )[0]
        for forbidden in (
            "g_rac_rfi_receipt", "rfi_disposition", "context_authority_",
            "context_boundary_", "g_state.", "rac_child_reject",
            "ns_dr_rac_rfi_committed", "vm_read", "vm_write", "gpr(",
            "regs()", "scheduler_saved_r1=", "saved_r1=", ".active=false",
        ):
            self.assertNotIn(forbidden, body)
        self.assertIn("authority=none boundary_stage=0 boundary_commit=0", observer)

    def test_scheduler_save_is_exact_one_shot_and_fail_closed(self):
        mixed = self.run_case("nk-context-scheduler-mixed-rails")
        self.assertIn("canonical_key=1fdff100 one_way=1", mixed)
        self.assertIn("first=68fff400/00009000 engine=1", mixed)
        retry = self.run_case("nk-context-scheduler-retry")
        self.assertIn("started=1 stored=1 sealed=1 retries=2 rejected=0", retry)
        duplicate = self.run_case("nk-context-scheduler-duplicate")
        self.assertIn("started=1 stored=1 sealed=1 retries=0 rejected=1", duplicate)
        self.assertIn("one_way=0", duplicate)
        intervening = self.run_case("nk-context-scheduler-intervening")
        self.assertIn("started=1 stored=0 sealed=0 retries=0 rejected=2", intervening)
        wrong = self.run_case("nk-context-scheduler-wrong")
        self.assertIn("started=1 stored=0 sealed=0 retries=0 rejected=1", wrong)
        before = self.run_case("nk-context-rfi-before-scheduler")
        self.assertIn("one_way=0", before)
        self.assertIn("rejected=1", before)

        observer = (ROOT / "src/machine/nk_dr_boundary_observer.cpp").read_text()
        self.assertNotIn("0x500ef24cu", observer)
        self.assertNotIn("diagnostic_untyped_k", observer)
        self.assertNotIn("RAC-NATIVE-PRODUCER", observer)
        self.assertNotIn("0x00f245acu", observer)

    def test_scoped_rac_child_rejects_unexplained_generation_drift(self):
        report = self.run_case("nk-context-scoped-child-drift")
        self.assertIn(
            "[DR-RAC-CHILD-LINEAGE] started=1 child_restore=1 child_save=1 "
            "parent_restore=1 consumed=0 rejected=1",
            report,
        )
        self.assertIn("canonical_key=1fdff100", report)
        self.assertIn("state=INVALID", report)

    def test_scoped_rac_child_lineage_reuses_bounded_receipts(self):
        report = self.run_case("nk-context-scoped-child-repeated")
        self.assertIn(
            "[DR-RAC-CHILD-LINEAGE] started=2 child_restore=2 child_save=2 "
            "parent_restore=2 consumed=2 rejected=0 ambiguity=0 overflow=0",
            report,
        )
        self.assertIn("canonical_key=1fdff100", report)
        self.assertIn("second_key=0", report)

    def test_scoped_rac_child_rejects_overlap_and_global_poison_drains_it(self):
        overlap = self.run_case("nk-context-scoped-child-overlap")
        self.assertIn(
            "started=1 child_restore=0 child_save=0 parent_restore=0 "
            "consumed=0 rejected=1 ambiguity=1 overflow=0 pending_shutdown=0",
            overlap,
        )
        poisoned = self.run_case("nk-context-scoped-child-poison")
        self.assertIn("started=1 child_restore=0", poisoned)
        self.assertIn("rejected=1 ambiguity=1 overflow=0 pending_shutdown=0", poisoned)
        self.assertIn("poisons=1", poisoned)

    def test_global_poison_drains_a_distinct_active_scoped_child(self):
        report = self.run_case("nk-context-scoped-active-poison")
        self.assertIn(
            "started=1 child_restore=0 child_save=0 parent_restore=0 "
            "consumed=0 rejected=1 ambiguity=0 overflow=0 pending_shutdown=0",
            report,
        )
        self.assertIn("poisons=1", report)
        self.assertIn("[DR-STACK-EPOCH] verdict=INCONCLUSIVE state=INVALID", report)

    def test_scoped_child_save_requires_the_active_scoped_slot(self):
        source = (ROOT / "src/machine/nk_dr_boundary_observer.cpp").read_text()
        self.assertIn(
            "scoped_candidate>=0 && g_rac_scoped_active!=scoped_candidate",
            source,
        )
        self.assertIn("rac_child_reject((unsigned)scoped_candidate);", source)

    def test_rte_correlation_fails_closed(self):
        mismatch = self.run_case("rte-target-mismatch")
        self.assertIn("[DR-RTE-CORRELATION] verdict=INCONCLUSIVE", mismatch)
        self.assertIn("target_mismatch=1", mismatch)
        self.assertIn("boundary_pop=0", mismatch)
        pending = self.run_case("rte-pending")
        self.assertIn("pending_shutdown=1", pending)
        self.assertIn("boundary_pop=0", pending)
        overflow = self.run_case("rte-overflow")
        self.assertIn("overflow=1", overflow)
        self.assertIn("pending_shutdown=8", overflow)

    def test_unretained_rte_evidence_survives_unrelated_epoch_loss(self):
        report = self.run_case("rte-unretained-survives-reject")
        self.assertIn("opened=1/0/0 completed=1/0/0", report)
        self.assertIn("retention=UNRETAINED", report)
        self.assertIn("boundary_pop=0", report)
        retained = self.run_case("rte-retained-loses-epoch")
        self.assertIn("opened=0/1/0 completed=0/0/0", retained)
        self.assertIn("epoch_loss=1", retained)

    def test_rte_prelude_and_nested_routes_are_lifo_scoped(self):
        prelude = self.run_case("rte-prelude-not-next")
        self.assertIn("opened=1/0/0 completed=0/0/0", prelude)
        self.assertIn("prelude_mismatch=1", prelude)
        self.assertIn("orphan=1", prelude)
        nested = self.run_case("rte-nested-lifo")
        self.assertIn("opened=2/0/0 completed=2/0/0", nested)
        self.assertIn("pending_shutdown=0", nested)
        self.assertIn("boundary_pop=0", nested)

    def test_r1_relocation_fail_closed_controls(self):
        for case, marker in (
                ("relocation-wrong-order", "unexpected_writer=1"),
                ("relocation-missing-successor", "missing_successor=1"),
                ("relocation-overlap", "overlap=1"),
                ("relocation-pending", "pending_shutdown=1"),
                ("relocation-wrong-destination", "wrong_destination=1"),
                ("relocation-alias-conflict", "alias_conflict=1"),
                ("relocation-wrong-returned", "wrong_returned=1"),
                ("relocation-epoch-loss", "epoch_loss=1")):
            report = self.run_case(case)
            self.assertIn("[DR-R1-RELOCATION] verdict=INCONCLUSIVE", report)
            self.assertIn(marker, report)
            if case != "relocation-epoch-loss":
                self.assertIn("[DR-STACK-EPOCH] verdict=INCONCLUSIVE", report)


if __name__ == "__main__":
    unittest.main()
