/*
 * qemu-gestalt-observer-plugin.c -- read-only Classic Mac OS Gestalt observer.
 *
 * This TCG plugin observes the Apple DR 68k emulator's architectural register
 * mapping without invoking a trap or changing guest state.  At an authentic
 * `_Gestalt` ($A1AD) candidate, PPC r24 is a raw 68k fetch-pointer sample;
 * only authenticated stub bytes justify a candidate instruction address.
 * r8 is 68k D0 (the selector), and r16 is 68k A0 (the result).
 * The observer pairs that entry with the exact 68k continuation and records
 * D0/A0 only after execution has left and returned to it.  This prevents a UI
 * preference from being mistaken for an installed runtime capability.
 *
 * Default inert.  Arm the generic Gestalt census with
 * NS_QEMU_GESTALT_OBSERVER=1.  NS_QEMU_PTCH420_VM_OBSERVER=1 additionally
 * follows one dynamically authenticated Boot3 GetResource('ptch',420) through
 * its Handle, indirect entry, return, and first organic Gestalt('vm  ').  The
 * latter emits only portable content identity (extent and bounded hash), never
 * a run-local heap address.  Both modes perform no guest-memory writes.
 * `NS_QEMU_PTCH420_FAST_ACTIVATION=1` stops broad r24 polling after that entry
 * and observes only the pinned `680688bc/c0/c4` activation receipt; it cannot
 * establish a payload return or VM result and reports that limit explicitly.
 *
 * Build on macOS (QEMU resolves the plugin API at load time):
 *   cc -O2 -fPIC -shared -Wl,-undefined,dynamic_lookup \
 *     -I/opt/homebrew/include $(pkg-config --cflags glib-2.0) \
 *     qemu-gestalt-observer-plugin.c $(pkg-config --libs glib-2.0) \
 *     -o /tmp/qemu-gestalt-observer-plugin.so
 */

#include <glib.h>
#include <qemu-plugin.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "qemu-selector0-bridge-state.h"
/* #1300: the SAME run-length segmentation the Sheep side runs, so the walk
 * shape is compared by one implementation and not two.  Selector NUMBERS and
 * page arguments are content, portable across the #974 address gap; PCs are
 * not, and none are compared here. */
#include "../../src/kpx_cpu/src/cpu/ppc/vm_walk_segments.h"
/* #1300: the SAME answer accounting the Sheep side runs, so a cross-engine
 * answer comparison is not made through two implementations. */
#include "../../src/kpx_cpu/src/cpu/ppc/vm_return_values.h"
#include "../../src/kpx_cpu/src/cpu/ppc/vm_postret_trail.h"
#include "../../src/kpx_cpu/src/cpu/ppc/vm_caller_continuation.h"
#include "../../src/kpx_cpu/src/cpu/ppc/vm_execution_map.h"
#include "qemu-final-selection-state.h"
#include "qemu-final-selection-rom.h"

QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;

#define SEL_FLMP 0x666c6d70u
#define SEL_VM   0x766d2020u
#define GESTALT_TRAP 0xa1adu
#define GET_RESOURCE_TRAP 0xa9a0u
#define PTCH_TYPE 0x70746368u
#define SAMPLE_CAP 2u
#define PTCH_ATTEMPT_CAP 4u
#define PTCH_PREFIX_CAP 64u
#define PTCH_OFFSET_CAP 256u
#define PTCH_TAIL_CAP 32u
#define PTCH_BYTE_WINDOW_CAP 4u
#define PTCH_BYTE_WINDOW_SIZE 80u
#define PTCH_C5_BRIDGE_COUNT 4u
#define PTCH_A0_BYTE_OFFSET 0x132cu
#define PTCH_A0_BYTE_OPCODE 0x4a10u
static const uint32_t g_ptch_c5_bridge_pcs[PTCH_C5_BRIDGE_COUNT] = {
    0x50008b30u, 0x50008b32u, 0x50092060u, 0x5009219eu };

/* The C5 resource is allocated in a different System heap on each rig, so a
 * raw PC cannot be compared.  These are the few payload-relative instruction
 * boundaries that bracket the VM decision path.  This is deliberately a
 * reach receipt, not an inferred branch outcome: TCG and SheepShaver sample
 * the DR at different PPC boundaries, and an unobserved raw fetch is not a
 * proof that the 68k instruction did not execute. */
struct ptch_landmark { uint32_t off; const char *name; };
static const struct ptch_landmark g_ptch_landmarks[] = {
    { 0x6b9c, "osevent-call" },
    { 0x6b9e, "osevent-return" },
    { 0x6bac, "modifier-branch" },
    { 0x6bcc, "hfs-lockrng-call" },
    { 0x6bce, "hfs-lockrng-return" },
    { 0x6c14, "decision" },
    { 0x6d46, "ceiling-first" },
    { 0x6d5c, "ceiling-second" },
    { 0x73e6, "range-ceiling" },
    { 0x741a, "vmglobals-alloc-branch" },
    { 0x741e, "vmglobals-store" },
    { 0x75ca, "range-construction" },
    { 0x76b6, "range-init-first-return" },
    { 0x76cc, "range-init-second-return" },
    { 0x76ec, "provider-wire" },
    { 0x3b0e, "vbl-post-set" },
    { 0x7a92, "page-sum" },
};
#define PTCH_LANDMARK_COUNT (sizeof(g_ptch_landmarks) / sizeof(g_ptch_landmarks[0]))

struct sample { uint32_t err, attrs, entry_pc, return_pc; };
static struct sample g_flmp[SAMPLE_CAP], g_vm[SAMPLE_CAP];
static unsigned g_flmp_n, g_vm_n, g_entries, g_returns, g_read_fail;
static int g_enabled, g_ptch_enabled, g_provider_loop_enabled, g_fast_bridge,
    g_final_selection_enabled, g_semantic_enabled, g_regs_resolved;
static uint32_t g_ptch_byte_window[PTCH_BYTE_WINDOW_CAP];
static unsigned g_ptch_byte_window_count;
static struct qemu_plugin_register *g_r1, *g_r3, *g_r8,
    *g_r6, *g_r10, *g_r11, *g_r13, *g_r14, *g_r15,
    *g_r9, *g_r16, *g_r18, *g_r20, *g_r22, *g_r24, *g_r30, *g_r31,
    *g_srr0, *g_srr1;
static GByteArray *g_regbuf, *g_membuf;
static int read_reg32(struct qemu_plugin_register *h, uint32_t *out);
static int read_long(uint32_t addr, uint32_t *out);

struct pending {
    int active, left_entry;
    uint32_t selector, continuation, entry_d0, entry_a0;
} g_pending;

/* These states intentionally name lifecycle, not an address.  A failure is
 * retained in the summary rather than being silently reinterpreted as a later
 * unrelated ptch load. */
enum ptch_state {
    PTCH_IDLE, PTCH_GETRESOURCE, PTCH_HAVE_HANDLE, PTCH_JSR_PENDING,
    PTCH_PAYLOAD, PTCH_VM_PENDING, PTCH_DONE
};
enum ptch_inner_call_state {
    PTCH_INNER_IDLE, PTCH_INNER_JSR, PTCH_INNER_TARGET, PTCH_INNER_DONE,
    PTCH_INNER_REJECT
};
struct ptch_observation {
    enum ptch_state state;
    uint32_t loader, handle, mp, extent, prefix_hash, syszone;
    uint32_t get_sp, jsr_sp, payload_sp, payload_return, vm_continuation,
             vm_entry_a0;
    uint32_t offsets[PTCH_OFFSET_CAP], tail_offsets[PTCH_TAIL_CAP];
    uint32_t postinit_offsets[PTCH_OFFSET_CAP], postinit_tail_offsets[PTCH_TAIL_CAP];
    uint64_t tail_repeats[PTCH_TAIL_CAP];
    uint64_t postinit_tail_repeats[PTCH_TAIL_CAP];
    unsigned offset_count, tail_count, tail_next;
    unsigned postinit_offset_count, postinit_tail_count, postinit_tail_next;
    uint64_t offset_dropped;
    uint64_t postinit_offset_dropped;
    int postinit_armed;
    int vm_left;
    unsigned vbl_post_set, vbl_pre_set, vbl_read_fail, vbl_logs;
    unsigned attempts, getresource, handles, jsr, entries, payload_returns;
    unsigned vm_calls, vm_results, reject, read_fail;
    unsigned a0_byte_status, a0_byte_hits;
    uint32_t a0_byte_addr;
    uint8_t a0_byte_value;
    unsigned provider_range_hits, provider_loop_hits, provider_loop_rejects;
    unsigned provider_call_calls, provider_call_entries;
    int provider_call_active;
    int provider_valid;
    uint32_t provider, provider_call_sp, provider_call_return, provider_call_arg;
    /* #1148 heap-diff step 2b: does the oracle's PC ever ENTER the zero-bodied list
     * region (provider+0x600..+0x800)?  New's r24 spins there; if QEMU's never does,
     * New wild-jumps into data QEMU only reads as data (control-flow divergence). */
    uint64_t list_region_hits; uint32_t list_region_lo, list_region_hi;
    unsigned landmark_hits[PTCH_LANDMARK_COUNT];
    unsigned c5_bridge_hits[PTCH_C5_BRIDGE_COUNT];
    enum ptch_inner_call_state inner_state;
    uint32_t inner_target_sp;
    unsigned inner_reject;
    unsigned fast_bridge_state, fast_bridge_samples, fast_bridge_mismatch;
    unsigned fast_bridge_inner_continuations;
    uint32_t fast_bridge_r1, fast_bridge_r22, fast_bridge_continuation;
} g_ptch;
static struct NsQemuSelector0Bridge g_selector0_bridge;
static uint32_t g_selector0_provider, g_selector0_call_sp, g_selector0_call_return;
static unsigned g_selector0_chain_stage;

/* ---- #1166 relocation-neutral post-selector12 trajectory -----------------
 *
 * This is deliberately a semantic ladder rather than a PC oracle.  Every
 * payload comparison is relative to the dynamically authenticated ptch/420
 * base.  Outside addresses are raw detail only and never become event IDs.
 * r24 is the DR prefetch PC (executed instruction + 2).
 */
#define SEM_EVENT_COUNT 9u
#define SEM_TAIL_CAP 1000000u
static const char *const g_sem_event[SEM_EVENT_COUNT] = {
    "selector12-helper-result", "selector12-wrapper-rts-ready",
    "continuation-first-outside", "interrupt-service", "defer-selector0",
    "critical-acquire", "defer-selector1", "critical-release", "resume-783a"
};
static struct {
    unsigned active, stage, finished, overflow, read_fail, wrong_a7, vm_success;
    uint64_t transitions, tail_transitions, seq;
    uint32_t last_r24;
    unsigned have_last, hits[SEM_EVENT_COUNT], first_seq[SEM_EVENT_COUNT];
    unsigned interrupt_route; uint32_t wrapper_a7;
} g_sem;

static void sem_hit(unsigned idx, const char *detail)
{
    if (idx >= SEM_EVENT_COUNT) return;
    ++g_sem.hits[idx];
    if (g_sem.first_seq[idx]) return;
    g_sem.first_seq[idx] = (unsigned)++g_sem.seq;
    char b[256];
    snprintf(b, sizeof(b),
             "[SEM-LANDMARK] seq=%u event_id=%s hits=1 first%s%s\n",
             g_sem.first_seq[idx], g_sem_event[idx],
             detail && *detail ? " " : "", detail && *detail ? detail : "");
    qemu_plugin_outs(b);
}

static int sem_require_a7(uint32_t wanted, const char *where)
{
    uint32_t a7;
    if (!read_reg32(g_r1, &a7)) {
        ++g_sem.read_fail;
        char b[128]; snprintf(b, sizeof(b),
            "[QEMU-SEMANTIC] READ-FAIL where=%s register=a7\n", where);
        qemu_plugin_outs(b); return 0;
    }
    if (a7 != wanted) {
        ++g_sem.wrong_a7;
        char b[160]; snprintf(b, sizeof(b),
            "[QEMU-SEMANTIC] WRONG-A7 where=%s got=%08x wanted=%08x stage=%u\n",
            where, a7, wanted, g_sem.stage);
        qemu_plugin_outs(b); return 0;
    }
    return 1;
}

static void sem_record(uint32_t r24)
{
    if (!g_semantic_enabled || g_sem.finished || !g_ptch.handles ||
        g_ptch.extent != 31776u || g_ptch.prefix_hash != 0xd5e69250u)
        return;
    if (g_sem.have_last && r24 == g_sem.last_r24) return;
    g_sem.last_r24 = r24; g_sem.have_last = 1; ++g_sem.transitions;
    const uint64_t hi = (uint64_t)g_ptch.mp + g_ptch.extent;
    const int inside = r24 >= g_ptch.mp && (uint64_t)r24 < hi;
    const uint32_t off = inside ? r24 - g_ptch.mp : 0u;

    if (!g_sem.active) {
        if (!inside || off != 0x4c58u) return; /* selector-13 return token */
        g_sem.active = 1; g_sem.stage = 1;
        qemu_plugin_outs("[QEMU-SEMANTIC] anchored ptch420-post-selector13 "
                         "pc_convention=r24-pc-plus-2\n");
        return;
    }
    if (g_sem.stage >= 6 && ++g_sem.tail_transitions > SEM_TAIL_CAP) {
        g_sem.overflow = 1; g_sem.finished = 1;
        qemu_plugin_outs("[QEMU-SEMANTIC] CAP-REACHED transitions=1000000\n");
        return;
    }

    /* Tag the selector-12 generation itself; a later unrelated helper visit
     * must not inherit the selector-13 anchor. */
    if (g_sem.stage == 1 && inside && off == 0x4ca8u) {
        if (!read_reg32(g_r1, &g_sem.wrapper_a7)) {
            ++g_sem.read_fail;
            qemu_plugin_outs("[QEMU-SEMANTIC] READ-FAIL where=wrapper-entry register=a7\n");
            return;
        }
        g_sem.stage = 2; return;
    }
    if (g_sem.stage == 2 && inside && off == 0x112cu) {
        uint32_t d0 = 0;
        if (!read_reg32(g_r8, &d0)) { ++g_sem.read_fail; return; }
        char d[48]; snprintf(d, sizeof(d), "d0=%08x off=0000112a", d0);
        sem_hit(0, d); g_sem.stage = 3; return;
    }
    if (g_sem.stage == 3 && inside && off == 0x4cb2u) {
        if (!sem_require_a7(g_sem.wrapper_a7, "wrapper-rts-ready")) return;
        sem_hit(1, "off=00004cb0 observation=rts-fetch-ready");
        g_sem.stage = 4; return;
    }
    if (g_sem.stage == 4 && inside && off == 0x4bc4u) {
        if (!sem_require_a7(g_sem.wrapper_a7 + 4u, "handler-resume")) return;
        g_sem.stage = 5; return;
    }
    if (g_sem.stage == 5 && inside && off == 0x4bc6u) {
        if (!sem_require_a7(g_sem.wrapper_a7 + 6u, "handler-rts-ready")) return;
        g_sem.stage = 6; return;
    }
    if (g_sem.stage == 6 && !inside) {
        if (!sem_require_a7(g_sem.wrapper_a7 + 10u, "first-outside")) return;
        char d[96];
        snprintf(d, sizeof(d), "r24=%08x actual=%08x proof=post-wrapper-transfer",
                 r24, r24 - 2u);
        sem_hit(2, d); g_sem.stage = 7; return;
    }
    if (g_sem.stage == 7 && inside &&
        (off == 0x4728u || off == 0x4740u)) {
        g_sem.interrupt_route = off == 0x4728u ? 22u : 26u;
        char d[32]; snprintf(d, sizeof(d), "route=%u", g_sem.interrupt_route);
        sem_hit(3, d); g_sem.stage = 8; return;
    }
    if ((g_sem.stage == 8 || g_sem.stage == 10) && inside && off == 0x4f98u) {
        uint32_t sp, selector;
        if (!read_reg32(g_r1, &sp) || !read_long(sp + 4u, &selector)) {
            ++g_sem.read_fail; return;
        }
        if (g_sem.stage == 8 && selector == 0u) {
            sem_hit(4, "selector=0 off=00004f96"); g_sem.stage = 9;
        } else if (g_sem.stage == 10 && selector == 1u) {
            sem_hit(6, "selector=1 off=00004f96"); g_sem.stage = 11;
        }
        return;
    }
    if (g_sem.stage == 9 && inside && off == 0x3aecu) {
        sem_hit(5, "off=00003aea"); g_sem.stage = 10; return;
    }
    if (g_sem.stage == 11 && inside && off == 0x3b4cu) {
        sem_hit(7, "off=00003b4a"); g_sem.stage = 12; return;
    }
    if (g_sem.stage == 12 && inside && off == 0x783cu) {
        sem_hit(8, "off=0000783a"); g_sem.stage = 13; g_sem.finished = 1;
    }
}

static void sem_emit_summary(void)
{
    if (!g_semantic_enabled) return;
    const unsigned identity = g_ptch.handles && g_ptch.extent == 31776u &&
        g_ptch.prefix_hash == 0xd5e69250u;
    const unsigned closed = g_sem.stage == 13u;
    char b[512];
    snprintf(b, sizeof(b),
             "[QEMU-SEMANTIC] summary identity=%u active=%u stage=%u "
             "transitions=%llu tail=%llu read_fail=%u wrong_a7=%u vm_success=%u "
             "closed=%u overflow=%u route=%u no-forge=read-only\n",
             identity, g_sem.active, g_sem.stage,
             (unsigned long long)g_sem.transitions,
             (unsigned long long)g_sem.tail_transitions, g_sem.read_fail,
             g_sem.wrong_a7, g_sem.vm_success, closed, g_sem.overflow,
             g_sem.interrupt_route);
    qemu_plugin_outs(b);
    if (!identity || !g_sem.active || !g_sem.vm_success) return;
    for (unsigned i = 0; i < SEM_EVENT_COUNT; ++i) {
        snprintf(b, sizeof(b),
                 "[SEM-LANDMARK-ARM] event_id=%s identity=ptch420:7c20:d5e69250 "
                 "base=authenticated postpublish=1 anchor=ptch420-post-selector13 "
                 "liveness=1 read_fail=%u close_chain=defer0-acquire-defer1-release-resume783a "
                 "closed=%u overflow=%u pc_convention=r24-pc-plus-2\n",
                 g_sem_event[i], g_sem.read_fail || g_sem.wrong_a7 ? 1u : 0u,
                 closed, g_sem.overflow ? 1u : 0u);
        qemu_plugin_outs(b);
    }
}

/* ---- #1151 VM DISPATCH SELECTOR CENSUS (NS_QEMU_VM_SELECTOR_CENSUS=1) ----
 * A CONTENT census, deliberately not an address one.  The ptch/420 VM engine
 * reaches the NanoKernel through a table of thin 68k stubs that each set
 * d0 = <selector> and execute the F-line word $FE06.  The selector NUMBER is
 * portable across the ROM-family address gap (#974) by construction, which is
 * why this comparison is legitimate where a PC comparison is not.
 *
 * Scope, stated up front: entries are recorded only when the DR's 68k PC (r24)
 * is sampled at an arena block head with the payload-resident $FE06 word under
 * it.  That can UNDERCOUNT.  A selector that APPEARS is proof it was issued; a
 * selector that does not appear is NOT proof it was never issued.  The static
 * table scan below is the companion that bounds the vocabulary independently
 * of execution sampling. */
#define VMSEL_CAP 64u
#define VMSEL_STATIC_CAP 64u
struct vmsel_row {
    uint32_t selector, stub_off, first_ret, last_ret;
    uint64_t calls, calls_after_return, calls_after_done;
    unsigned rets, after_payload_return, first_seq;
    /* #1300 ORDERING SNAPSHOT, taken at this selector's FIRST issue.
     * `first_occurrence_rank` (above) orders the selectors' first APPEARANCES,
     * which is not enough to answer the open question: it says selector 8
     * appeared before selector 7, not how much selector-8 work preceded
     * selector 7.  Our parked arm issues 31,754 selector-8 calls and zero
     * selector 7, so "how many selector-8 calls had the ORACLE made when it
     * first issued selector 7" is the one number that says whether our arm
     * ran past that point.  Selector counts are the only vocabulary the two
     * arms share -- the ROM families differ and no PC comparison is legitimate
     * across the #974 address gap.  Milestone selectors are fixed here, not
     * computed, so a later reader can see exactly what was anchored on. */
    uint64_t first_at_total_calls;   /* run-wide $FE06 calls before this one   */
    uint64_t first_at_sel8;          /* VMMarkBacking  calls so far (M3)       */
    uint64_t first_at_sel3;          /* VMIsResident   calls so far (M2)       */
    uint64_t first_at_sel10;         /* VMGetPhysicalPage calls so far         */
    uint64_t first_at_sel19;         /* VMGetPTEntryGivenPage calls so far     */
    uint64_t first_at_sel2;          /* VMFinalInit    calls so far (M1)       */
    uint64_t first_at_edges_done;    /* post-PTCH_DONE edge witness so far     */
    uint64_t first_at_ms;            /* monotonic ms since the census armed    */
    unsigned first_ptch_state;       /* ptch state machine at first issue      */
};
static struct vmsel_row g_vmsel[VMSEL_CAP];
static unsigned g_vmsel_n, g_vmsel_overflow, g_vmsel_read_fail;
static int g_vmsel_enabled, g_vmsel_pending, g_vmsel_static_done, g_vmsel_anchored;
static uint32_t g_vmsel_anchor, g_vmsel_last_pc;
static unsigned g_vmsel_unshaped, g_vmsel_d0_mismatch, g_vmsel_unshaped_sites;
static unsigned g_vmsel_unanchored, g_vmsel_offtable, g_vmsel_seq;
/* #1300 ordering: run-wide $FE06 call total, and the census's t0. */
static uint64_t g_vmsel_total_calls;
static uint64_t g_vmsel_t0_ms;

/* Monotonic milliseconds.  Wall-clock is DESCRIPTIVE here only: it locates the
 * first issue inside the oracle's own boot for the reader.  It is never used to
 * compare the two arms -- the engines run at different speeds, so a cross-engine
 * time comparison would be a category error. */
static uint64_t vmsel_now_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000ull + (uint64_t)(ts.tv_nsec / 1000000ull);
}

/* A selector reaches the NanoKernel through more than one stub offset (19 and 20
 * each have three on this dispatch), so a milestone count must SUM the rows for
 * that selector, not read one row. */
static uint64_t vmsel_calls_for(uint32_t sel)
{
    uint64_t t = 0;
    for (unsigned i = 0; i < g_vmsel_n; ++i)
        if (g_vmsel[i].selector == sel) t += g_vmsel[i].calls;
    return t;
}
/* ---- #1300 WALK SHAPE (NS_QEMU_VM_WALK_TRACE=1) -------------------------
 * The Sheep side measured that our arm's `VMIsResident` traffic is a small
 * number of monotone sweeps of ONE fixed page range, and that the last thing
 * it ever does is complete that sweep and fall silent -- while the oracle, at
 * about that point in its boot, starts issuing `VMMarkResident` (7), which our
 * arm never issues at all.  Whether those are two views of one event needs the
 * oracle's OWN walk shape, from the same segmentation code, plus one number
 * the census could not produce: where in that walk the first selector 7 falls.
 *
 * Scope is inherited from vmsel_census() and is weaker than the Sheep side's:
 * entries are sampled at authenticated dispatch stubs, so this can UNDERCOUNT.
 * A run boundary manufactured by a MISSED call is indistinguishable from a real
 * one, which is why the verdict below leans on the range endpoints (which a
 * dropped sample cannot invent) and not on the run count. */
#define VMWALK_N 4u
static int g_vmwalk_enabled;
static struct NsVmWalkTrace g_vmwalk[VMWALK_N];
static const uint32_t g_vmwalk_sel[VMWALK_N] = { 3u, 8u, 10u, 19u };
/* Snapshot of the selector-3 walk at the FIRST selector-7 issue: the one
 * measurement that says whether the oracle's return half begins at the end of
 * the survey our arm stops on, or somewhere unrelated to it. */
static int g_vmwalk_sel7_seen;
static uint64_t g_vmwalk_sel7_at_sel3_calls, g_vmwalk_sel7_at_sel3_runs;
static uint32_t g_vmwalk_sel7_at_sel3_end, g_vmwalk_sel7_at_sel3_max;
static uint64_t g_vmwalk_sel7_at_total_calls;

/* ---- #1300 ANSWERS (NS_QEMU_VM_RET_TRACE=1) ------------------------------
 * #1368 named the campaign's standing gap: every instrument records the
 * bridge's ARGUMENTS, none records what `VMIsResident` ANSWERED, and the two
 * engines' answers over the same survey are directly comparable content.
 *
 * The oracle reads the answer out of 68k D0 (PPC r8) after the trap returns --
 * the same value the Sheep side reads as r3 at its arena return point, one
 * instruction before `mr r8,r3` hands it to D0.  Same quantity, two engines.
 *
 * WHY TWO CENSUSES.  The pre-existing `first_ret`/`last_ret` capture pairs an
 * answer only when the very next observed 68k-PC edge is the word AFTER the
 * trap.  Measured on the archived q2 run, that holds for stubs that store the
 * result (`$FE06 ; movea.l ...`: selector 10 paired 204,950 of 204,954) and
 * almost never for stubs shaped `$FE06 ; rts` (selector 3 paired 146 of
 * 375,888) -- the `rts` is folded and the intermediate PC is never sampled.
 * A 0.04% sample published as "the answer" is exactly the error this campaign
 * keeps making, so:
 *   - EXACT pairs only on that next-word edge.  Small, and sound by
 *     construction.
 *   - RELAXED pairs on the FIRST edge after the trap whatever its PC.  The trap
 *     has returned by then (r24 has moved past the stub), but the caller may
 *     already have clobbered D0, so it is SUSPECTED on its own.
 * EXACT is a strict subset of RELAXED, which makes it an IN-BAND control: if
 * the two distributions agree, RELAXED is validated by the subset it contains;
 * if they disagree, RELAXED is discarded and the exact sample stands alone.
 * Neither is ever summed with the other. */
/* #1300: retain RAW r24 at QEMU arena TB entries. These are fetch-pointer
 * samples, not canonical 68k instructions. Never subtract two to manufacture
 * a cross-engine PC join; the existing census uses that candidate only after
 * authenticating the FE06 stub bytes. Block partitions/repeat counts differ. */
static int g_vmtrail_enabled;
static struct NsTrailCensus g_vmtrail;
static uint64_t g_vmtrail_steps, g_vmtrail_return_inexact, g_vmtrail_return_failed;
static int g_vmcont_enabled;
static struct NsContinuation g_vmcont;
enum VmContLoss { CONT_R24, CONT_OPCODE, CONT_NEXT, CONT_AUTH, CONT_A0,
    CONT_CALLER, CONT_OWNER, CONT_BYTES, CONT_ANSWER, CONT_LOSS_COUNT };
static uint64_t g_vmcont_attempts, g_vmcont_loss[CONT_LOSS_COUNT];
static unsigned g_vmcont_refusals;
/* Single vCPU only (including maximum/hotplug capacity): callbacks own this
 * state until QEMU's exit callback after vCPU quiescence. Never stack-allocate
 * the ~500KiB accumulator or read it from a concurrent shutdown callback. */
static int g_vmmap_enabled,g_vmmap_pending;
static struct NsExecutionMap g_vmmap;
static struct NsContEvent g_vmmap_anchor;
static uint64_t g_vmmap_anchor_ordinal;
static uint64_t g_vmmap_candidates,g_vmmap_refused,g_vmmap_abandoned,g_vmmap_blind;
static uint64_t g_vmmap_returns,g_vmmap_invalid_returns,g_vmmap_clock_calls,g_vmmap_clock_fail,g_vmmap_raw_fail,g_vmmap_raw_invalid;
static unsigned g_vmmap_countdown[NS_EXEC_LANES];
struct VmMapMarker { uint32_t caller,answer;unsigned exact; };
static struct VmMapMarker g_vmmap_marker[NS_EXEC_MARKERS];
#define VMMAP_CLOCK_STRIDE 4096u
#define VMMAP_SAMPLE_NS UINT64_C(100000000)
static void vmmap_observe_return(uint32_t pc,uint16_t opcode);
static void vmmap_observe(unsigned lane,uint32_t pc,int pc_ok,int read_failed);
static void vmmap_configure(const qemu_info_t *info);
static void vmmap_report(void);
static void vmcont_loss(enum VmContLoss reason) {
    if (!g_vmcont_enabled) return;
    ++g_vmcont.losses; ++g_vmcont_loss[reason];
    if(g_vmmap_enabled && g_vmmap_pending && reason<=CONT_AUTH) {
        g_vmmap_pending=0;++g_vmmap_blind;
    }
}
static void vmcont_configure(void) {
    const char *e=getenv("NS_QEMU_VM_CALLER_CONTINUATION");
    g_vmcont_enabled=e && !strcmp(e,"1");
    ns_cont_init(&g_vmcont);
    memset(g_vmcont_loss,0,sizeof(g_vmcont_loss));
    g_vmcont_attempts=0;g_vmcont_refusals=0;
    if (g_vmcont_enabled && !g_vmsel_enabled) {
        g_vmcont_enabled=0;
        qemu_plugin_outs("[QEMU-VM-CONT] UNARMABLE needs NS_QEMU_VM_SELECTOR_CENSUS=1; nothing measured\n");
    }
    if (g_vmcont_enabled && g_fast_bridge) {
        g_vmcont_enabled=0;
        qemu_plugin_outs("[QEMU-VM-CONT] UNARMABLE NS_QEMU_PTCH420_FAST_ACTIVATION bypasses sampled lane; nothing measured\n");
    }
    if (g_vmcont_enabled)
        qemu_plugin_outs("[QEMU-VM-CONT] ARMED read-only sampled-FE06 anchor=sel3:200fc caller=live-payload+1196 cap=anchor+32 first_raw=first-subsequent-arena-sample-after-answer not-RTS-landing no-forge=1\n");
}

static int g_vmret_enabled;
static struct NsVmRetCensus g_vmret_exact, g_vmret_relaxed;
static const uint32_t g_vmret_sel[NS_VM_RET_TRACKERS] = { 3u, 8u, 10u, 19u };

/* #1300 WINDOW WITNESS.  A zero is only readable next to proof that the
 * instrument was alive in the window the zero is about.  g_vmsel_edges_done
 * counts 68k-PC edges this same call site saw AFTER the ptch/420 state
 * machine reached PTCH_DONE -- i.e. after VM bring-up, through Finder.  If it
 * is 0 every post-DONE row is UNMEASURED, not a count of 0. */
static uint64_t g_vmsel_edges_done;
static uint32_t g_vmsel_unshaped_pc;
static uint32_t g_vmsel_pending_pc;
static unsigned g_vmsel_pending_idx;
static uint32_t g_vmsel_static_off[VMSEL_STATIC_CAP];
static uint16_t g_vmsel_static_sel[VMSEL_STATIC_CAP];
static unsigned g_vmsel_static_n, g_vmsel_static_overflow, g_vmsel_static_readfail;
static struct NsQemuFinalSelection g_final_selection;
static uint32_t g_final_source_path_hash;
static struct NsQfsRomPlan g_final_rom_plan;
static unsigned g_final_rom_failed_page = NS_QFS_ROM_PAGES;

static void resolve_regs(void);
static int read_reg32(struct qemu_plugin_register *h, uint32_t *out);
static int read_long(uint32_t addr, uint32_t *out);

/* Once the dynamic C5 entry is authenticated, full arena polling is needlessly
 * expensive for the activation transfer.  These exact PPC callbacks are the
 * same three-word receipt NewSheep uses: r24=[r22+4], then r1=r22+8, then the
 * resumed 68k fetch.  They are installed statically but are inert unless the
 * authenticated C5 stack page is live. */
static void ptch_fast_bridge_exec_cb(unsigned int vcpu, void *udata)
{
    (void)vcpu;
    if (!g_fast_bridge || g_ptch.state != PTCH_PAYLOAD) return;
    const uint32_t site = (uint32_t)(uintptr_t)udata;
    resolve_regs();
    uint32_t r1, r22, r24;
    if (!read_reg32(g_r1, &r1) || !read_reg32(g_r22, &r22) ||
        !read_reg32(g_r24, &r24) ||
        ((r1 ^ g_ptch.payload_sp) & 0xffff0000u) != 0)
        return;
    if (site == 0x680688bcu) {
        g_ptch.fast_bridge_r1 = r1;
        g_ptch.fast_bridge_r22 = r22;
        g_ptch.fast_bridge_state = 1;
        return;
    }
    if (site == 0x680688c0u && g_ptch.fast_bridge_state == 1) {
        if (r1 != g_ptch.fast_bridge_r1) {
            ++g_ptch.fast_bridge_mismatch;
            g_ptch.fast_bridge_state = 0;
            return;
        }
        g_ptch.fast_bridge_continuation = r24;
        g_ptch.fast_bridge_state = 2;
        return;
    }
    if (site == 0x680688c4u && g_ptch.fast_bridge_state == 2) {
        if (r1 != g_ptch.fast_bridge_r22 + 8u ||
            r24 != g_ptch.fast_bridge_continuation) {
            ++g_ptch.fast_bridge_mismatch;
            g_ptch.fast_bridge_state = 0;
            return;
        }
        ++g_ptch.fast_bridge_samples;
        if (r24 == 0x50008b32u) {
            ++g_ptch.fast_bridge_inner_continuations;
            if (g_ptch.fast_bridge_inner_continuations == 1)
                qemu_plugin_outs("[QEMU-PTCH420] FAST-ACTIVATION inner-continuation=50008b32 "
                                 "(C5-authenticated; read-only)\n");
        }
        if (g_ptch.fast_bridge_samples == 1) {
            char b[192];
            snprintf(b, sizeof(b),
                     "[QEMU-PTCH420] FAST-ACTIVATION continuation=%08x "
                     "(C5-authenticated; read-only)\n", r24);
            qemu_plugin_outs(b);
        }
        g_ptch.fast_bridge_state = 0;
    }
}

/* The NewSheep receipt found these exact-ROM inner-call/return candidates only
 * while an authenticated C5 payload was live.  Keep the oracle comparison at
 * the same scope and stack-page relation: a ROM PC alone is otherwise just a
 * very hot, cross-boot coincidence.  This records execution, not a claimed
 * call edge, and never mutates the guest. */
static void ptch_record_c5_stack_bridge(uint32_t pc)
{
    if (g_ptch.state != PTCH_PAYLOAD ||
        ((pc & 0xff000000u) != 0x50000000u))
        return;
    unsigned i;
    for (i = 0; i < PTCH_C5_BRIDGE_COUNT; ++i)
        if (pc == g_ptch_c5_bridge_pcs[i]) break;
    if (i == PTCH_C5_BRIDGE_COUNT) return;
    uint32_t sp;
    if (!read_reg32(g_r1, &sp) ||
        ((sp ^ g_ptch.payload_sp) & 0xffff0000u) != 0)
        return;
    const unsigned hit = ++g_ptch.c5_bridge_hits[i];
    if (hit != 1) return;
    char b[192];
    snprintf(b, sizeof(b),
             "[QEMU-PTCH420] C5-STACK-BRIDGE pc=%08x sp=%08x "
             "(C5-stack-window; no ownership claim)\n", pc, sp);
    qemu_plugin_outs(b);
}

/* A raw hit at 50008b32 is not a call return.  This tiny FSM requires the
 * exact `jsr (a0)` producer, the target's saved 68k continuation, and the
 * restored stack at that continuation—all while the authenticated C5 payload
 * and its stack page remain live.  Callback stack timing is architectural
 * evidence here, not a reason to fabricate or repair a frame. */
static void ptch_inner_call_receipt(uint32_t pc, uint16_t opcode)
{
    if (g_ptch.state != PTCH_PAYLOAD ||
        g_ptch.inner_state == PTCH_INNER_DONE ||
        g_ptch.inner_state == PTCH_INNER_REJECT)
        return;
    uint32_t sp;
    if (!read_reg32(g_r1, &sp) ||
        ((sp ^ g_ptch.payload_sp) & 0xffff0000u) != 0)
        return;
    uint32_t a0, saved;
    if (g_ptch.inner_state == PTCH_INNER_IDLE) {
        if (pc != 0x50008b30u) return;
        if (!read_reg32(g_r16, &a0) || opcode != 0x4e90u || a0 != 0x50092060u) {
            ++g_ptch.inner_reject; g_ptch.inner_state = PTCH_INNER_REJECT;
            return;
        }
        g_ptch.inner_state = PTCH_INNER_JSR;
        return;
    }
    if (g_ptch.inner_state == PTCH_INNER_JSR) {
        if (pc != 0x50092060u || !read_long(sp, &saved) || saved != 0x50008b32u) {
            ++g_ptch.inner_reject; g_ptch.inner_state = PTCH_INNER_REJECT;
            return;
        }
        g_ptch.inner_target_sp = sp;
        g_ptch.inner_state = PTCH_INNER_TARGET;
        return;
    }
    if (g_ptch.inner_state == PTCH_INNER_TARGET) {
        /* The target may execute arbitrary ROM words and nested calls.  Only its
         * named continuation can complete this receipt; an interior hit is not
         * a malformed return. */
        if (pc != 0x50008b32u) return;
        if (sp != g_ptch.inner_target_sp + 4u) {
            ++g_ptch.inner_reject; g_ptch.inner_state = PTCH_INNER_REJECT;
            return;
        }
        g_ptch.inner_state = PTCH_INNER_DONE;
    }
}

static void ptch_record_landmark(uint32_t pc, uint16_t opcode, uint16_t next)
{
    if (g_ptch.state != PTCH_PAYLOAD || pc < g_ptch.mp ||
        (uint64_t)pc >= (uint64_t)g_ptch.mp + g_ptch.extent)
        return;
    const uint32_t off = pc - g_ptch.mp;
    for (unsigned i = 0; i < PTCH_LANDMARK_COUNT; ++i) {
        if (off != g_ptch_landmarks[i].off)
            continue;
        const unsigned hit = ++g_ptch.landmark_hits[i];
        if (hit == 1) {
            char b[192];
            snprintf(b, sizeof(b),
                     "[QEMU-PTCH420-LADDER] observed name=%s pc_offset=%08x "
                     "opcode=%04x next=%04x\n",
                     g_ptch_landmarks[i].name, off, opcode, next);
            qemu_plugin_outs(b);
        }
        return;
    }
}

static void ptch_record_offset(uint32_t r24)
{
    if (g_ptch.state != PTCH_PAYLOAD || r24 < g_ptch.mp ||
        (uint64_t)r24 >= (uint64_t)g_ptch.mp + g_ptch.extent)
        return;
    const uint32_t off = r24 - g_ptch.mp;
    if (g_ptch.offset_count < PTCH_OFFSET_CAP) {
        if (!g_ptch.offset_count || g_ptch.offsets[g_ptch.offset_count - 1] != off)
            g_ptch.offsets[g_ptch.offset_count++] = off;
    } else if (g_ptch.tail_count &&
               g_ptch.tail_offsets[(g_ptch.tail_next - 1u) & (PTCH_TAIL_CAP - 1u)] == off) {
        ++g_ptch.tail_repeats[(g_ptch.tail_next - 1u) & (PTCH_TAIL_CAP - 1u)];
    } else {
        ++g_ptch.offset_dropped;
        const unsigned slot = g_ptch.tail_next++ & (PTCH_TAIL_CAP - 1u);
        g_ptch.tail_offsets[slot] = off;
        g_ptch.tail_repeats[slot] = 1;
        if (g_ptch.tail_count < PTCH_TAIL_CAP) ++g_ptch.tail_count;
    }
}

static void ptch_record_postinit_offset(uint32_t pc, uint32_t r24)
{
    if (g_ptch.state != PTCH_PAYLOAD || pc < g_ptch.mp ||
        (uint64_t)pc >= (uint64_t)g_ptch.mp + g_ptch.extent)
        return;
    if (pc == g_ptch.mp + 0x76ccu && !g_ptch.postinit_armed) {
        g_ptch.postinit_armed = 1;
        g_ptch.postinit_offset_count = g_ptch.postinit_tail_count =
            g_ptch.postinit_tail_next = 0;
        g_ptch.postinit_offset_dropped = 0;
        qemu_plugin_outs("[QEMU-PTCH420] postinit-trajectory armed offset=000076cc\n");
        return;
    }
    if (!g_ptch.postinit_armed) return;
    const uint32_t off = r24 - g_ptch.mp;
    if (g_ptch.postinit_offset_count < PTCH_OFFSET_CAP) {
        if (!g_ptch.postinit_offset_count ||
            g_ptch.postinit_offsets[g_ptch.postinit_offset_count - 1] != off)
            g_ptch.postinit_offsets[g_ptch.postinit_offset_count++] = off;
    } else if (g_ptch.postinit_tail_count &&
               g_ptch.postinit_tail_offsets[(g_ptch.postinit_tail_next - 1u) &
                                             (PTCH_TAIL_CAP - 1u)] == off) {
        ++g_ptch.postinit_tail_repeats[(g_ptch.postinit_tail_next - 1u) &
                                       (PTCH_TAIL_CAP - 1u)];
    } else {
        ++g_ptch.postinit_offset_dropped;
        const unsigned slot = g_ptch.postinit_tail_next++ & (PTCH_TAIL_CAP - 1u);
        g_ptch.postinit_tail_offsets[slot] = off;
        g_ptch.postinit_tail_repeats[slot] = 1;
        if (g_ptch.postinit_tail_count < PTCH_TAIL_CAP) ++g_ptch.postinit_tail_count;
    }
}

static void resolve_regs(void)
{
    if (g_regs_resolved) return;
    g_regs_resolved = 1;
    GArray *regs = qemu_plugin_get_registers();
    if (!regs) return;
    for (guint i = 0; i < regs->len; ++i) {
        qemu_plugin_reg_descriptor *d =
            &g_array_index(regs, qemu_plugin_reg_descriptor, i);
        if (!d->name) continue;
        if (!strcmp(d->name, "r1")) g_r1 = d->handle;
        else if (!strcmp(d->name, "r3")) g_r3 = d->handle;
        else if (!strcmp(d->name, "r6")) g_r6 = d->handle;
        else if (!strcmp(d->name, "r8")) g_r8 = d->handle;
        else if (!strcmp(d->name, "r9")) g_r9 = d->handle;
        else if (!strcmp(d->name, "r10")) g_r10 = d->handle;
        else if (!strcmp(d->name, "r11")) g_r11 = d->handle;
        else if (!strcmp(d->name, "r13")) g_r13 = d->handle;
        else if (!strcmp(d->name, "r14")) g_r14 = d->handle;
        else if (!strcmp(d->name, "r15")) g_r15 = d->handle;
        else if (!strcmp(d->name, "r16")) g_r16 = d->handle;
        else if (!strcmp(d->name, "r18")) g_r18 = d->handle;
        else if (!strcmp(d->name, "r20")) g_r20 = d->handle;
        else if (!strcmp(d->name, "r22")) g_r22 = d->handle;
        else if (!strcmp(d->name, "r24")) g_r24 = d->handle;
        else if (!strcmp(d->name, "r30")) g_r30 = d->handle;
        else if (!strcmp(d->name, "r31")) g_r31 = d->handle;
        else if (!strcmp(d->name, "srr0")) g_srr0 = d->handle;
        else if (!strcmp(d->name, "srr1")) g_srr1 = d->handle;
    }
    g_array_free(regs, TRUE);
}

static int read_reg32(struct qemu_plugin_register *h, uint32_t *out)
{
    if (!h) return 0;
    if (!g_regbuf) g_regbuf = g_byte_array_new();
    g_byte_array_set_size(g_regbuf, 0);
    if (!qemu_plugin_read_register(h, g_regbuf) || g_regbuf->len < 4) return 0;
    const guint8 *p = g_regbuf->data + g_regbuf->len - 4;
    *out = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
    return 1;
}

static int read_word(uint32_t addr, uint16_t *out)
{
    if (!g_membuf) g_membuf = g_byte_array_new();
    g_byte_array_set_size(g_membuf, 2);
    if (!qemu_plugin_read_memory_vaddr(addr, g_membuf, 2) || g_membuf->len < 2)
        return 0;
    *out = ((uint16_t)g_membuf->data[0] << 8) | g_membuf->data[1];
    return 1;
}

static int read_byte(uint32_t addr, uint8_t *out)
{
    if (!g_membuf) g_membuf = g_byte_array_new();
    g_byte_array_set_size(g_membuf, 1);
    if (!qemu_plugin_read_memory_vaddr(addr, g_membuf, 1) || g_membuf->len < 1)
        return 0;
    *out = g_membuf->data[0];
    return 1;
}

/* Observe one portable payload instruction while the authenticated ptch/420
 * body is active.  A0 is the live 68k address register (PPC r16), and the byte
 * is fetched only through QEMU's guest virtual-memory API.  This deliberately
 * does not translate A0 into a host pointer: doing so could make host backing
 * bytes look like the value the emulated 68k instruction actually consumes. */
static void ptch_record_a0_byte(uint32_t pc, uint16_t opcode)
{
    if (g_ptch.state != PTCH_PAYLOAD || pc != g_ptch.mp + PTCH_A0_BYTE_OFFSET ||
        g_ptch.a0_byte_status)
        return;
    ++g_ptch.a0_byte_hits;
    if (opcode != PTCH_A0_BYTE_OPCODE) {
        g_ptch.a0_byte_status = 2; /* exact PC reached, instruction not authenticated */
        return;
    }
    if (!read_reg32(g_r16, &g_ptch.a0_byte_addr)) {
        g_ptch.a0_byte_status = 3;
        return;
    }
    if (!read_byte(g_ptch.a0_byte_addr, &g_ptch.a0_byte_value)) {
        g_ptch.a0_byte_status = 4;
        return;
    }
    g_ptch.a0_byte_status = 1;
    char b[192];
    snprintf(b, sizeof(b),
             "[QEMU-PTCH420] A0-BYTE offset=0000132c opcode=4a10 "
             "a0=%08x guest-vaddr-byte=%02x source=qemu-plugin-vaddr-read\n",
             g_ptch.a0_byte_addr, g_ptch.a0_byte_value);
    qemu_plugin_outs(b);
}

static int read_long(uint32_t addr, uint32_t *out)
{
    if (!g_membuf) g_membuf = g_byte_array_new();
    g_byte_array_set_size(g_membuf, 4);
    if (!qemu_plugin_read_memory_vaddr(addr, g_membuf, 4) || g_membuf->len < 4)
        return 0;
    *out = ((uint32_t)g_membuf->data[0] << 24) |
           ((uint32_t)g_membuf->data[1] << 16) |
           ((uint32_t)g_membuf->data[2] << 8) | g_membuf->data[3];
    return 1;
}

/* ---- #1166 StartVM UNMASK-DWELL oracle (NS_QEMU_STARTVM_DWELL=1) ----
 *
 * THE QUESTION (#1166): on a healthy boot, how long is the interval between
 * the `move.w %d0,%sr` that closes StartVM's IPL-7 critical section (payload
 * offset +0x7836) and the worker's `rts` (+0x78f8)?  On our emulator that
 * interval is 0.065 s at best and up to 131 s, and nobody knows whether that
 * is guest behaviour or our own slowness.
 *
 * EVERYTHING HERE IS PAYLOAD-RELATIVE (content), never an address carried
 * from our machine layer.  The base `g_ptch.mp` is the dynamically
 * authenticated ptch/420 handle master pointer (extent + prefix hash), and
 * the level-2 autovector is READ LIVE from guest longword 0x68 rather than
 * assumed.  QEMU stays a BEHAVIOUR oracle: no address printed below may be
 * cited for our machine layer.
 *
 * r24 is the DR's 68k prefetch PC = instruction leader + 2, so every landmark
 * below is matched at `leader + 2`.
 *
 * Read-only: registers via qemu_plugin_read_register, memory via
 * qemu_plugin_read_memory_vaddr.  No guest write, no trap, no breakpoint.
 * (Rig hazard: gdbstub watchpoints do NOT work on this rig and wedge QEMU --
 * I1151-QEMU-68K-MMU-ORACLE.md §5.1.  This plugin uses neither.)
 */
#define DW_WINDOW_CAP 8u
#define DW_EXC_CAP    12u
#define DW_STUB_LO    0x46a2u   /* ptch420 VBR forwarding stubs, 6 bytes each */
#define DW_STUB_HI    0x4822u
#define DW_STUB_N     64u
#define DW_TRACE_CAP  4096u

/* payload-relative INSTRUCTION LEADERS; matched at leader+2 against r24. */
#define DW_OFF_LATCH   0x7836u   /* move.w %d0,%sr  -- StartVM unmask        */
#define DW_OFF_RTS     0x78f8u   /* the worker's rts                        */
/* ENDPOINT ROBUSTNESS.  Matching one single instruction is unsound on this rig:
 * the plugin only sees the DR at arena block heads, so an unobserved fetch is
 * NOT proof the 68k instruction did not execute (I1151-QEMU-68K-MMU-ORACLE.md).
 * Run 2 of this lane hit exactly that -- the +0x78fa fetch was never observed
 * even though the payload provably returned.  So the window closes on the
 * FIRST observation of any instruction in the worker's EXIT BAND, and the run
 * also carries a run-wide observability control for each band member. */
#define DW_BAND_N 6u
static const uint32_t g_dw_band[DW_BAND_N] = {
    0x78aeu,  /* exec +0x78ac  lea %sp@(62),%sp   (success epilogue)  */
    0x78b2u,  /* exec +0x78b0  bras 0x78f0                            */
    0x78f2u,  /* exec +0x78f0  moveml %fp@(-54),...                   */
    0x78f8u,  /* exec +0x78f6  unlk %fp                               */
    0x78fau,  /* exec +0x78f8  rts   -- the nominal endpoint          */
    0x78acu,  /* exec +0x78aa  moveq #0,%d0                           */
};
#define DW_OFF_DEFER   0x4f96u   /* the published defer callback (services  */
                                 /*   slot +0x48 of [$0CF0])                */
#define DW_OFF_ACQ     0x3aeau   /* selector 0 -- the VM-defer ACQUIRE      */
#define DW_OFF_SET14   0x3b0cu   /* ori.w #16384,0x160  (SET bit 14)        */
#define DW_OFF_REL     0x3b4au   /* selector 1 -- the VM-defer RELEASE      */
#define DW_OFF_CLR14   0x3bc6u   /* andi.w #-16385,0x160 (CLEAR bit 14)     */
#define DW_OFF_STUB26  0x473eu   /* ptch420's own VBR stub 26 (via [0x68])  */

struct dw_window {
    int64_t  t_latch_us, t_rts_us;
    uint64_t fetch_latch, fetch_rts;   /* distinct-r24 transitions           */
    uint64_t cb_latch, cb_rts;         /* arena callback invocations         */
    uint32_t ticks_latch, ticks_rts;   /* guest Ticks ($16A), 60 Hz          */
    int      ticks_ok_latch, ticks_ok_rts;
    uint16_t s160_latch, s160_rts;     /* VBLQueue qFlags; bit 14 = VM defer */
    int      s160_ok_latch, s160_ok_rts;
    uint16_t c72_latch, c74_latch, c72_rts, c74_rts;  /* VMGlobals+72/+74    */
    int      vmg_ok_latch, vmg_ok_rts;
    unsigned hit_l2, hit_stub26, hit_defer, hit_acq, hit_rel,
             hit_set14, hit_clr14;     /* landmark hits INSIDE the window    */
    unsigned n_out;                    /* distinct r24 outside the payload   */
    int      closed;
    uint32_t close_off;
    int64_t  t_return_us;   /* payload return to loader+0x20 (upper bound) */
};

static int g_dwell_enabled;
static struct {
    int      open;                     /* a window is currently open         */
    int      finished;                 /* all windows closed and capped      */
    uint64_t next_ctl;                 /* next callback count to sample Ticks*/
    int64_t  next_beat_us;
    unsigned stub_hits[DW_STUB_N];
    unsigned n_exc;
    uint64_t band_seen[DW_BAND_N];   /* run-wide, window-independent control */
    int64_t  t_return_us;
    uint32_t worker_max_off;  int64_t worker_last_us;
    int      vbr_dumped;
    unsigned n_win, latches, overflow;
    uint64_t fetches, cbs;             /* run-wide counters                  */
    uint32_t last_r24;
    int      have_last;
    uint32_t l2vec;  int l2_ok;        /* longword [0x68], read live         */
    /* positive control for the memory reads */
    uint32_t ticks_first, ticks_last;  int ticks_ctl_ok;
    uint32_t vmg;                      /* [$0B78]                            */
    /* in-window trace of distinct consecutive r24, payload-relative */
    uint32_t trace[DW_TRACE_CAP]; uint32_t trep[DW_TRACE_CAP];
    unsigned n_trace, trace_dropped;
    struct dw_window win[DW_WINDOW_CAP];
} g_dw;

static void dw_trace(uint32_t r24)
{
    if (g_dw.n_trace && g_dw.trace[g_dw.n_trace - 1] == r24) {
        ++g_dw.trep[g_dw.n_trace - 1];
        return;
    }
    if (g_dw.n_trace >= DW_TRACE_CAP) { ++g_dw.trace_dropped; return; }
    g_dw.trace[g_dw.n_trace] = r24;
    g_dw.trep[g_dw.n_trace] = 1;
    ++g_dw.n_trace;
}

/* Snapshot the three guest cells the completing/non-completing arms differ on.
 * All three are LOW MEMORY, i.e. guest state and not an address claim. */
static void dw_snapshot(int at_latch, struct dw_window *w)
{
    uint32_t t; uint16_t s;
    /* SELF-CONSISTENCY CONTROL on the low-memory read.  Rig hazard 5.3: a
     * guest-virtual read is served through whichever address space the CPU is
     * in, so the SAME address can return different bytes on successive
     * samples.  Two back-to-back reads of Ticks must agree (they are ~16 ms
     * apart at 60 Hz and these are microseconds apart); if they do not, the
     * tick channel is poisoned for this endpoint and must not be reported. */
    {
        uint32_t t1, t2;
        if (read_long(0x16au, &t1) && read_long(0x16au, &t2) && t1 != t2) {
            char cb2[160];
            snprintf(cb2, sizeof(cb2),
                     "[QEMU-DWELL] TICKS-READ-INCONSISTENT at_latch=%d %u vs %u "
                     "-- guest-tick channel POISONED for this endpoint\n",
                     at_latch, t1, t2);
            qemu_plugin_outs(cb2);
        }
    }
    if (read_long(0x16au, &t)) {
        if (at_latch) { w->ticks_latch = t; w->ticks_ok_latch = 1; }
        else          { w->ticks_rts   = t; w->ticks_ok_rts   = 1; }
        if (!g_dw.ticks_ctl_ok) { g_dw.ticks_first = t; g_dw.ticks_ctl_ok = 1; }
        g_dw.ticks_last = t;
    }
    if (read_word(0x160u, &s)) {
        if (at_latch) { w->s160_latch = s; w->s160_ok_latch = 1; }
        else          { w->s160_rts   = s; w->s160_ok_rts   = 1; }
    }
    uint32_t vmg;
    if (read_long(0xb78u, &vmg) && vmg) {
        uint16_t c72, c74;
        g_dw.vmg = vmg;
        if (read_word(vmg + 72u, &c72) && read_word(vmg + 74u, &c74)) {
            if (at_latch) { w->c72_latch = c72; w->c74_latch = c74; w->vmg_ok_latch = 1; }
            else          { w->c72_rts   = c72; w->c74_rts   = c74; w->vmg_ok_rts   = 1; }
        }
    }
}

static void dw_emit_window(unsigned i)
{
    const struct dw_window *w = &g_dw.win[i];
    char b[640];
    if (!w->closed) {
        snprintf(b, sizeof(b),
                 "[QEMU-DWELL] window=%u NOT-CLOSED-BY-OBSERVATION latch_t=%.6f "
                 "s160_latch=%04x vmg72=%u vmg74=%u worker_max_off=%08x "
                 "upper_bound_s=%s%.6f "
                 "-- the exit band was never OBSERVED; this is an instrument "
                 "limit, not a guest fact (see band_seen= control)\n",
                 i, (double)w->t_latch_us / 1e6, w->s160_latch,
                 w->c72_latch, w->c74_latch, g_dw.worker_max_off,
                 g_dw.t_return_us ? "" : "UNBOUNDED:",
                 g_dw.t_return_us
                    ? (double)(g_dw.t_return_us - w->t_latch_us) / 1e6 : 0.0);
        qemu_plugin_outs(b);
        return;
    }
    const double dwell = (double)(w->t_rts_us - w->t_latch_us) / 1e6;
    const long tick_d = w->ticks_ok_latch && w->ticks_ok_rts
        ? (long)(w->ticks_rts - w->ticks_latch) : -1;
    snprintf(b, sizeof(b),
             "[QEMU-DWELL] window=%u closed_at_payload_off=%08x "
             "dwell_host_s=%.6f dwell_guest_ticks=%ld "
             "fetches=%" PRIu64 " arena_cbs=%" PRIu64 " "
             "s160=%04x->%04x bit14=%u->%u vmg72=%u->%u vmg74=%u->%u "
             "l2_entries=%u stub26=%u defer_cb=%u acquire=%u release=%u "
             "set14=%u clr14=%u r24_outside_payload=%u\n",
             i, w->close_off, dwell, tick_d,
             w->fetch_rts - w->fetch_latch, w->cb_rts - w->cb_latch,
             w->s160_latch, w->s160_rts,
             (w->s160_latch >> 14) & 1u, (w->s160_rts >> 14) & 1u,
             w->c72_latch, w->c72_rts, w->c74_latch, w->c74_rts,
             w->hit_l2, w->hit_stub26, w->hit_defer, w->hit_acq, w->hit_rel,
             w->hit_set14, w->hit_clr14, w->n_out);
    qemu_plugin_outs(b);
}

/* Called once per observed arena instruction, with the DR's 68k PC. */
static void dw_record(uint32_t r24)
{
    if (!g_dwell_enabled || !g_ptch.mp || !g_ptch.extent) return;
    ++g_dw.cbs;
    if (g_dw.have_last && r24 == g_dw.last_r24) return;
    g_dw.last_r24 = r24; g_dw.have_last = 1;
    ++g_dw.fetches;

    const uint64_t hi = (uint64_t)g_ptch.mp + g_ptch.extent;
    const int inside = (r24 >= g_ptch.mp && (uint64_t)r24 < hi);
    const uint32_t off = inside ? (r24 - g_ptch.mp) : 0u;

    struct dw_window *w = g_dw.open ? &g_dw.win[g_dw.n_win - 1] : NULL;

    /* POSITIVE CONTROL, run-wide and independent of any window: sample the
     * guest 60 Hz Ticks counter periodically.  A dwell reported in guest ticks
     * is only meaningful if this control shows the same read advancing. */
    if (g_dw.cbs >= g_dw.next_ctl) {
        g_dw.next_ctl = g_dw.cbs + 2000000u;
        uint32_t t;
        if (read_long(0x16au, &t)) {
            if (!g_dw.ticks_ctl_ok) { g_dw.ticks_first = t; g_dw.ticks_ctl_ok = 1; }
            g_dw.ticks_last = t;
        }
    }

    if (w) {
        /* A window that stays open is the interesting outcome; say so while it
         * is happening rather than only at exit. */
        const int64_t now = g_get_monotonic_time();
        if (now >= g_dw.next_beat_us) {
            g_dw.next_beat_us = now + 5000000;
            char hb[256];
            uint32_t t = 0; (void)read_long(0x16au, &t);
            snprintf(hb, sizeof(hb),
                     "[QEMU-DWELL] window=%u OPEN elapsed_s=%.3f fetches=%" PRIu64
                     " ticks=%u\n", g_dw.n_win - 1,
                     (double)(now - w->t_latch_us) / 1e6,
                     g_dw.fetches - w->fetch_latch, t);
            qemu_plugin_outs(hb);
        }
        if (inside) dw_trace(off); else { dw_trace(0x80000000u); ++w->n_out; }
        if (inside && off >= DW_STUB_LO + 2u && off < DW_STUB_HI + 2u) {
            /* r24 is the prefetch PC = leader + 2; index off the LEADER or the
             * third word of every 6-byte stub is charged to the next stub. */
            const unsigned idx = ((off - 2u) - DW_STUB_LO) / 6u;
            if (idx < DW_STUB_N) ++g_dw.stub_hits[idx];
            if (!g_dw.vbr_dumped) {
                g_dw.vbr_dumped = 1;
                qemu_plugin_outs("[QEMU-DWELL] VBR table (payload+0x45a0, 64 longs, "
                                 "payload-relative) vec:target=");
                for (unsigned v = 0; v < 64u; ++v) {
                    uint32_t e;
                    char vb[48];
                    if (!read_long(g_ptch.mp + 0x45a0u + 4u * v, &e)) continue;
                    snprintf(vb, sizeof(vb), "%u:%s%08x,", v,
                             (e >= g_ptch.mp && (uint64_t)e < hi) ? "+" : "@",
                             (e >= g_ptch.mp && (uint64_t)e < hi) ? e - g_ptch.mp : e);
                    qemu_plugin_outs(vb);
                }
                qemu_plugin_outs("\n");
                /* The stubs FORWARD through the original low-memory vector
                 * table, so the low-mem longs name what each stub reaches. */
                qemu_plugin_outs("[QEMU-DWELL] low-memory 68k vector table "
                                 "(longs at 0x00..0xfc) vec:handler=");
                for (unsigned v = 0; v < 64u; ++v) {
                    uint32_t e; char vb[40];
                    if (!read_long(4u * v, &e)) continue;
                    snprintf(vb, sizeof(vb), "%u:%08x,", v, e);
                    qemu_plugin_outs(vb);
                }
                qemu_plugin_outs("\n");
            }
        }
        if (!inside && g_dw.n_exc < DW_EXC_CAP) {
            ++g_dw.n_exc;
            char eb[256];
            snprintf(eb, sizeof(eb),
                     "[QEMU-DWELL] window=%u excursion=%u r24_outside=%08x "
                     "is_l2_autovector=%d\n", g_dw.n_win - 1, g_dw.n_exc, r24,
                     g_dw.l2_ok && (r24 == g_dw.l2vec || r24 == g_dw.l2vec + 2u));
            qemu_plugin_outs(eb);
        }
        if (inside) {
            if (off == DW_OFF_DEFER  + 2u) ++w->hit_defer;
            if (off == DW_OFF_ACQ    + 2u) ++w->hit_acq;
            if (off == DW_OFF_SET14  + 2u) ++w->hit_set14;
            if (off == DW_OFF_REL    + 2u) ++w->hit_rel;
            if (off == DW_OFF_CLR14  + 2u) ++w->hit_clr14;
            if (off == DW_OFF_STUB26 + 2u) ++w->hit_stub26;
        } else if (g_dw.l2_ok && r24 == g_dw.l2vec + 2u) {
            ++w->hit_l2;
        }
    }

    if (!inside) return;

    /* Run-wide observability control for every endpoint candidate: a zero here
     * means the instrument cannot see that fetch at all, which is a very
     * different statement from "the guest did not execute it". */
    for (unsigned k = 0; k < DW_BAND_N; ++k)
        if (off == g_dw_band[k]) ++g_dw.band_seen[k];

    if (off >= 0x7830u && off <= 0x78fcu) {
        if (off > g_dw.worker_max_off) g_dw.worker_max_off = off;
        g_dw.worker_last_us = g_get_monotonic_time();
    }

    /* PRE-MASK tick probe.  If the dwell's tick advance is a BACKLOG drained at
     * the unmask (rather than real elapsed 60 Hz periods, which 11 ms of host
     * time cannot contain), Ticks must already be ~75 behind here. */
    if ((off == 0x7828u || off == 0x7832u) && !g_dw.open && !g_dw.n_win) {
        uint32_t t;
        if (read_long(0x16au, &t)) {
            char pb[160];
            snprintf(pb, sizeof(pb),
                     "[QEMU-DWELL] pre-latch payload_off=%08x ticks=%u t=%.6f\n",
                     off - 2u, t, (double)g_get_monotonic_time() / 1e6);
            qemu_plugin_outs(pb);
        }
    }

    if (off == DW_OFF_LATCH + 2u && !g_dw.open) {
        ++g_dw.latches;
        if (g_dw.n_win >= DW_WINDOW_CAP) { ++g_dw.overflow; return; }
        w = &g_dw.win[g_dw.n_win++];
        memset(w, 0, sizeof(*w));
        g_dw.open = 1;
        w->t_latch_us = g_get_monotonic_time();
        w->fetch_latch = g_dw.fetches; w->cb_latch = g_dw.cbs;
        if (!g_dw.l2_ok && read_long(0x68u, &g_dw.l2vec) && g_dw.l2vec)
            g_dw.l2_ok = 1;
        dw_snapshot(1, w);
        char b[256];
        snprintf(b, sizeof(b),
                 "[QEMU-DWELL] window=%u LATCH payload_off=%08x t=%.6f "
                 "l2_autovector=%s s160=%04x\n",
                 g_dw.n_win - 1, DW_OFF_LATCH,
                 (double)w->t_latch_us / 1e6,
                 g_dw.l2_ok ? "READ" : "UNAVAILABLE", w->s160_latch);
        qemu_plugin_outs(b);
        return;
    }

    int band = 0;
    for (unsigned k = 0; k < DW_BAND_N; ++k) if (off == g_dw_band[k]) band = 1;
    if (band && g_dw.open) {
        w->close_off = off - 2u;
        w->t_rts_us = g_get_monotonic_time();
        w->fetch_rts = g_dw.fetches; w->cb_rts = g_dw.cbs;
        dw_snapshot(0, w);
        w->closed = 1;
        g_dw.open = 0;
        dw_emit_window(g_dw.n_win - 1);
        if (g_dw.n_win >= 2u) g_dw.finished = 1;   /* stop paying for polling */
    }
}

static void dw_emit_summary(void)
{
    if (!g_dwell_enabled) return;
    char b[512];
    snprintf(b, sizeof(b),
             "[QEMU-DWELL] summary windows=%u latches=%u overflow=%u "
             "payload_base=%s l2_autovector=%s vmglobals=%s "
             "ticks_control_first=%u ticks_control_last=%u ticks_advanced=%d\n",
             g_dw.n_win, g_dw.latches, g_dw.overflow,
             g_ptch.mp ? "AUTHENTICATED" : "UNAVAILABLE",
             g_dw.l2_ok ? "READ" : "UNAVAILABLE",
             g_dw.vmg ? "READ" : "UNAVAILABLE",
             g_dw.ticks_first, g_dw.ticks_last,
             g_dw.ticks_ctl_ok && g_dw.ticks_last > g_dw.ticks_first);
    qemu_plugin_outs(b);
    qemu_plugin_outs("[QEMU-DWELL] endpoint observability control "
                     "(run-wide fetches seen per exit-band member) off:seen=");
    for (unsigned k = 0; k < DW_BAND_N; ++k) {
        snprintf(b, sizeof(b), "%s+%04x:%" PRIu64,
                 k ? "," : "", g_dw_band[k] - 2u, g_dw.band_seen[k]);
        qemu_plugin_outs(b);
    }
    snprintf(b, sizeof(b), "\n[QEMU-DWELL] worker_max_off=%08x "
             "payload_return_t=%.6f\n",
             g_dw.worker_max_off, (double)g_dw.t_return_us / 1e6);
    qemu_plugin_outs(b);
    /* The level-2 autovector value is the one run-local address printed, and
     * it is printed only so the trace can be read; it is NOT transferable. */
    if (g_dw.l2_ok) {
        snprintf(b, sizeof(b),
                 "[QEMU-DWELL] runlocal l2_autovector=%08x (run-local, NOT an "
                 "address oracle)\n", g_dw.l2vec);
        qemu_plugin_outs(b);
    }
    for (unsigned i = 0; i < g_dw.n_win; ++i) dw_emit_window(i);
    {
        int any = 0;
        for (unsigned i = 0; i < DW_STUB_N; ++i) if (g_dw.stub_hits[i]) any = 1;
        if (any) {
            qemu_plugin_outs("[QEMU-DWELL] in-window VBR forwarding-stub hits "
                             "(stub index = 68k vector number) idx:hits=");
            for (unsigned i = 0; i < DW_STUB_N; ++i) {
                if (!g_dw.stub_hits[i]) continue;
                snprintf(b, sizeof(b), "%u:%u,", i, g_dw.stub_hits[i]);
                qemu_plugin_outs(b);
            }
            qemu_plugin_outs("\n");
        }
    }
    if (g_dw.n_trace) {
        qemu_plugin_outs("[QEMU-DWELL] in-window trace (payload offsets, "
                         "80000000=outside payload) off:rep=");
        for (unsigned i = 0; i < g_dw.n_trace; ++i) {
            snprintf(b, sizeof(b), "%s%08x:%u", i ? "," : "",
                     g_dw.trace[i], g_dw.trep[i]);
            qemu_plugin_outs(b);
        }
        snprintf(b, sizeof(b), "\n[QEMU-DWELL] trace_records=%u dropped=%u\n",
                 g_dw.n_trace, g_dw.trace_dropped);
        qemu_plugin_outs(b);
    }
}

static const char *selector0_unavailable_name(enum NsQemuSelector0UnavailableReason reason)
{
    static const char *const names[] = {
        "none", "services-read", "provider-slot-read", "a2-reg-read",
        "a2-provider-slot-read", "sp-reg-read", "provider-prefix-read",
        "wrapper-word-read", "wrapper-register-read", "wrapper-stack-read",
        "entry-word-read", "r10-reg-read", "entry-r3-reg-read", "nk-word-read",
        "retirement-word-read", "r3-reg-read"
    };
    return (unsigned)reason < sizeof(names) / sizeof(names[0]) ?
        names[reason] : "invalid-reason";
}

static const char *selector0_reject_name(enum NsQemuSelector0RejectReason reason)
{
    static const char *const names[] = {
        "none", "chain-opcode", "provider-relation", "provider-prefix",
        "wrapper-call", "wrapper-word", "selector-r3", "stack-buffer",
        "stack-count", "arm-state", "entry-state", "entry-pc", "entry-word",
        "entry-r10", "landmark-state", "landmark-pc", "landmark-word",
        "retire-state", "retire-pc", "retire-word", "retire-result",
        "pending-duplicate", "pending-generation", "state-contract"
    };
    return (unsigned)reason < sizeof(names) / sizeof(names[0]) ?
        names[reason] : "invalid-reason";
}

static void selector0_reject(const char *stage,
                             enum NsQemuSelector0RejectReason reason,
                             unsigned index)
{
    if (g_selector0_bridge.stage == NS_QS0B_REJECT ||
        g_selector0_bridge.stage == NS_QS0B_UNAVAILABLE) return;
    ns_qs0b_reject(&g_selector0_bridge, reason, index);
    char b[192];
    snprintf(b, sizeof(b),
             "[QEMU-PTCH420] SELECTOR0-BRIDGE rejected stage=%s reason=%s index=%u\n",
             stage, selector0_reject_name(reason), index);
    qemu_plugin_outs(b);
}

static void selector0_report_state_reject(const char *stage, unsigned before)
{
    if (g_selector0_bridge.rejects == before) return;
    char b[192];
    snprintf(b, sizeof(b),
             "[QEMU-PTCH420] SELECTOR0-BRIDGE rejected stage=%s reason=%s index=%u\n",
             stage, selector0_reject_name(g_selector0_bridge.reject_reason),
             g_selector0_bridge.reject_reason_index);
    qemu_plugin_outs(b);
}

static void selector0_unavailable(const char *stage,
                                  enum NsQemuSelector0UnavailableReason reason,
                                  unsigned index)
{
    if (g_selector0_bridge.stage == NS_QS0B_REJECT ||
        g_selector0_bridge.stage == NS_QS0B_UNAVAILABLE) return;
    ns_qs0b_unavailable(&g_selector0_bridge, reason, index);
    char b[192];
    snprintf(b, sizeof(b),
             "[QEMU-PTCH420] SELECTOR0-BRIDGE unavailable stage=%s reason=%s index=%u\n",
             stage, selector0_unavailable_name(reason), index);
    qemu_plugin_outs(b);
}

/* Mint one owner from the authenticated ptch call chain and exact selector-0
 * wrapper. Numeric PPC addresses never create authority; addresses retained
 * below are run-local predicates and are never emitted as portable identity. */
static void ptch_selector0_arm(uint32_t pc, uint32_t r24,
                               uint16_t opcode, uint16_t next)
{
    if (g_ptch.state != PTCH_PAYLOAD ||
        g_selector0_bridge.stage >= NS_QS0B_ARMED) return;
    uint32_t services, provider, a0, a2, sp;
    if (g_selector0_chain_stage == 0 && pc == g_ptch.mp + 0x76ecu) {
        static const uint16_t prefix[] = {
            0x4e56, 0x0000, 0x48e7, 0x0708, 0x2a2e, 0x0008, 0x2878, 0x0b78
        };
        if (opcode != 0x4e90u) {
            selector0_reject("chain0", NS_QS0B_REJECT_CHAIN_OPCODE, 0); return;
        }
        if (!read_long(0x0cf0u, &services)) {
            selector0_unavailable("chain0", NS_QS0B_UNAVAIL_SERVICES_CELL, 0); return;
        }
        if (!read_long(services + 0x4cu, &provider)) {
            selector0_unavailable("chain0", NS_QS0B_UNAVAIL_PROVIDER_CELL, 0); return;
        }
        if (!read_reg32(g_r18, &a2)) {
            selector0_unavailable("chain0", NS_QS0B_UNAVAIL_A2_REGISTER, 0); return;
        }
        if (!read_long(a2 + 0x4cu, &a0)) {
            selector0_unavailable("chain0", NS_QS0B_UNAVAIL_A2_PROVIDER_FIELD, 0); return;
        }
        if (!read_reg32(g_r1, &sp)) {
            selector0_unavailable("chain0", NS_QS0B_UNAVAIL_SP_REGISTER, 0); return;
        }
        enum NsQemuSelector0RejectReason reject_reason = a0 == provider ?
            NS_QS0B_REJECT_NONE : NS_QS0B_REJECT_PROVIDER_RELATION;
        unsigned reject_index = 0;
        int valid = reject_reason == NS_QS0B_REJECT_NONE;
        for (unsigned i = 0; valid && i < sizeof(prefix) / sizeof(prefix[0]); ++i) {
            uint16_t word;
            if (!read_word(provider + 2u * i, &word)) {
                selector0_unavailable("chain0", NS_QS0B_UNAVAIL_PROVIDER_PREFIX, i);
                return;
            }
            if (word != prefix[i]) {
                valid = 0; reject_reason = NS_QS0B_REJECT_PROVIDER_PREFIX; reject_index = i;
            }
        }
        if (!valid) { selector0_reject("chain0", reject_reason, reject_index); return; }
        g_selector0_provider = provider;
        g_selector0_call_sp = sp;
        g_selector0_call_return = g_ptch.mp + 0x76eeu;
        g_selector0_chain_stage = 1;
        return;
    }
    if (g_selector0_chain_stage == 1 && r24 >= g_selector0_provider &&
        (uint64_t)r24 < (uint64_t)g_selector0_provider + 0x600u) {
        uint32_t saved;
        if (!read_reg32(g_r1, &sp)) {
            selector0_unavailable("chain1", NS_QS0B_UNAVAIL_SP_REGISTER, 0); return;
        }
        if (!read_long(sp, &saved)) {
            selector0_unavailable("chain1", NS_QS0B_UNAVAIL_WRAPPER_STACK, 0); return;
        }
        if (sp + 4u == g_selector0_call_sp && saved == g_selector0_call_return)
            g_selector0_chain_stage = 2;
    }
    if (g_selector0_chain_stage != 2 || pc != g_selector0_provider + 0x30u)
        return;
    static const uint16_t wrapper[] = {
        0x226f, 0x0004, 0x206f, 0x0008, 0x7000, 0xfe06, 0x4e75
    };
    enum NsQemuSelector0RejectReason reject_reason =
        opcode == 0x4ebau && next == 0x03b2u ?
            NS_QS0B_REJECT_NONE : NS_QS0B_REJECT_WRAPPER_CALL;
    unsigned reject_index = 0;
    int valid = reject_reason == NS_QS0B_REJECT_NONE;
    for (unsigned i = 0; valid && i < sizeof(wrapper) / sizeof(wrapper[0]); ++i) {
        uint16_t word;
        if (!read_word(g_selector0_provider + 0x3e4u + 2u * i, &word)) {
            selector0_unavailable("wrapper", NS_QS0B_UNAVAIL_WRAPPER_WORD, i);
            return;
        }
        if (word != wrapper[i]) {
            valid = 0; reject_reason = NS_QS0B_REJECT_WRAPPER_WORD; reject_index = i;
        }
    }
    uint32_t buffer, count, stack_buffer, stack_count;
    if (!read_reg32(g_r15, &buffer) || !read_reg32(g_r13, &count) ||
        !read_reg32(g_r1, &sp)) {
        selector0_unavailable("wrapper", NS_QS0B_UNAVAIL_WRAPPER_REGISTERS, 0); return;
    }
    if (!read_long(sp, &stack_buffer)) {
        selector0_unavailable("wrapper", NS_QS0B_UNAVAIL_WRAPPER_STACK, 0); return;
    }
    if (!read_long(sp + 4u, &stack_count)) {
        selector0_unavailable("wrapper", NS_QS0B_UNAVAIL_WRAPPER_STACK, 1); return;
    }
    if (!valid) { selector0_reject("wrapper", reject_reason, reject_index); return; }
    if (stack_buffer != buffer) {
        selector0_reject("wrapper", NS_QS0B_REJECT_STACK_BUFFER, 0); return;
    }
    if (stack_count != count) {
        selector0_reject("wrapper", NS_QS0B_REJECT_STACK_COUNT, 0); return;
    }
    /* The owned wrapper stages one generation-bound candidate.  The guest-vaddr
     * API is execution-context sensitive, so only the native callback may mint
     * the generation after authenticating its live word/R10/R3 relation. */
    const unsigned before = g_selector0_bridge.rejects;
    ns_qs0b_pending_owner(&g_selector0_bridge);
    selector0_report_state_reject("pending", before);
}

static void selector0_ppc_exec_cb(unsigned int vcpu, void *udata)
{
    (void)vcpu;
    if (!g_ptch_enabled || g_selector0_bridge.stage >= NS_QS0B_DONE) return;
    const uint32_t pc = (uint32_t)(uintptr_t)udata;
    if (pc == 0x00f18640u && !g_selector0_bridge.pending &&
        g_selector0_bridge.stage < NS_QS0B_ARMED) return;
    if (pc != 0x00f18640u && g_selector0_bridge.stage < NS_QS0B_ARMED) return;
    resolve_regs();
    uint32_t word;
    if (pc == 0x00f18640u) {
        if (!read_long(pc, &word)) {
            selector0_unavailable("entry", NS_QS0B_UNAVAIL_ENTRY_WORD, 0); return;
        }
        uint32_t r10, r3;
        if (!read_reg32(g_r10, &r10)) {
            selector0_unavailable("entry", NS_QS0B_UNAVAIL_R10_REGISTER, 0); return;
        }
        if (!read_reg32(g_r3, &r3)) {
            selector0_unavailable("entry", NS_QS0B_UNAVAIL_ENTRY_R3_REGISTER, 0); return;
        }
        const unsigned before = g_selector0_bridge.rejects;
        ns_qs0b_commit_pending_entry(&g_selector0_bridge, pc, word, r10, r3);
        selector0_report_state_reject("entry", before);
    } else {
        if (!read_long(pc, &word)) {
            selector0_unavailable("nk", NS_QS0B_UNAVAIL_NK_WORD, 0); return;
        }
        const unsigned before = g_selector0_bridge.rejects;
        ns_qs0b_step(&g_selector0_bridge, pc, word);
        selector0_report_state_reject("landmark", before);
    }
}

static void selector0_continuation_cb(uint32_t block_pc)
{
    if (g_selector0_bridge.stage != NS_QS0B_F18800 ||
        block_pc != g_selector0_bridge.continuation) return;
    uint32_t word, r3;
    if (!read_long(block_pc, &word)) {
        selector0_unavailable("retire", NS_QS0B_UNAVAIL_RETIRE_WORD, 0); return;
    }
    if (!read_reg32(g_r3, &r3)) {
        selector0_unavailable("retire", NS_QS0B_UNAVAIL_R3_REGISTER, 0); return;
    }
    const unsigned before = g_selector0_bridge.rejects;
    if (ns_qs0b_retire(&g_selector0_bridge, block_pc, word, r3))
        qemu_plugin_outs("[QEMU-PTCH420] SELECTOR0-BRIDGE ordered=1 entry=7d084378 "
                         "map-publish=4800acf5 branch=4bfffb90 result-load=38600000 "
                         "common-branch=48000008 r10-restore=7d1042a6 "
                         "dispatch=4bffa4b0 saved-r10=6806da60 retirement=2c03ffff "
                         "retired=1 r3=00000000\n");
    selector0_report_state_reject("retire", before);
}

static uint32_t qfs_hash_window(uint32_t start, unsigned bytes, int *ok)
{
    uint32_t h = 2166136261u;
    *ok = 0;
    for (unsigned off = 0; off < bytes; off += 4) {
        uint32_t word;
        if (!read_long(start + off, &word)) return 0;
        for (unsigned shift = 24; ; shift -= 8) {
            h = (h ^ ((word >> shift) & 0xffu)) * 16777619u;
            if (!shift) break;
        }
    }
    *ok = 1; return h;
}

static uint32_t qfs_hash_string(const char *s)
{
    uint32_t h = 2166136261u;
    for (; s && *s; ++s) h = (h ^ (uint8_t)*s) * 16777619u;
    return h;
}

static int qfs_translate_page(void *opaque, uint32_t addr, uint64_t *phys)
{
    (void)opaque; return qemu_plugin_translate_vaddr(addr, phys);
}

static int qfs_read_page(void *opaque, uint32_t addr, uint8_t *dst, size_t *len)
{
    GByteArray *page = opaque;
    g_byte_array_set_size(page, 0);
    const int ok = qemu_plugin_read_memory_vaddr(addr, page, NS_QFS_ROM_PAGE);
    if (!ok) return 0; /* page->len is unspecified on failure */
    *len = page->len;
    if (*len == NS_QFS_ROM_PAGE) memcpy(dst, page->data, *len);
    return 1;
}

static int qfs_read_word(void *opaque, uint32_t addr, uint32_t *word)
{
    (void)opaque; return read_long(addr, word);
}

static const char *qfs_hw_result_name(enum qemu_plugin_hwaddr_operation_result r)
{
    switch (r) {
    case QEMU_PLUGIN_HWADDR_OPERATION_OK: return "OK";
    case QEMU_PLUGIN_HWADDR_OPERATION_ERROR: return "ERROR";
    case QEMU_PLUGIN_HWADDR_OPERATION_DEVICE_ERROR: return "DEVICE_ERROR";
    case QEMU_PLUGIN_HWADDR_OPERATION_ACCESS_DENIED: return "ACCESS_DENIED";
    case QEMU_PLUGIN_HWADDR_OPERATION_INVALID_ADDRESS: return "INVALID_ADDRESS";
    case QEMU_PLUGIN_HWADDR_OPERATION_INVALID_ADDRESS_SPACE:
        return "INVALID_ADDRESS_SPACE";
    }
    return "UNKNOWN";
}

static int qfs_probe_vread(void *opaque, uint32_t addr, size_t bytes, size_t *len)
{
    GByteArray *probe = opaque;
    g_byte_array_set_size(probe, 0);
    const int ok = qemu_plugin_read_memory_vaddr(addr, probe, bytes);
    *len = probe->len; return ok;
}

static unsigned qfs_probe_hread(void *opaque, uint64_t addr, size_t bytes,
                                size_t *len)
{
    GByteArray *probe = opaque;
    g_byte_array_set_size(probe, 0);
    const enum qemu_plugin_hwaddr_operation_result r =
        qemu_plugin_read_memory_hwaddr(addr, probe, bytes);
    *len = probe->len; return (unsigned)r;
}

/* One bounded falsifier for the first page whose CPU translation succeeded but
 * virtual read failed.  It classifies backing and read-size behavior only; no
 * bytes from these probes are admitted to the ROM inventory or scanner. */
static void qfs_probe_first_page_read_failure(
    const struct NsQfsInventoryFailure *failure)
{
    static int emitted;
    if (emitted || !failure || !failure->valid) return;
    emitted = 1;
    GByteArray *probe = g_byte_array_new();
    struct NsQfsReadFailureProbe result;
    ns_qfs_probe_read_failure(probe, qfs_probe_vread, qfs_probe_hread,
                               failure, &result);
    const enum qemu_plugin_hwaddr_operation_result hw1 =
        (enum qemu_plugin_hwaddr_operation_result)result.hw1_result;
    const enum qemu_plugin_hwaddr_operation_result hwpage =
        (enum qemu_plugin_hwaddr_operation_result)result.hwpage_result;
    char b[512];
    snprintf(b, sizeof(b),
        "[QEMU-FINAL-SELECTION] ROM-READ-FAILURE-PROBE once=1 "
        "vaddr=%08x phys_first=%016llx phys_last=%016llx "
        "vaddr1_ok=%u vaddr1_len=%zu "
        "hw1=%s(%u) hw1_len=%zu hw4096=%s(%u) hw4096_len=%zu "
        "existing_vaddr4096=FAIL lengths=diagnostic-only admitted=0\n",
        failure->vaddr, (unsigned long long)failure->phys_first,
        (unsigned long long)failure->phys_last, result.vaddr1_ok != 0,
        result.vaddr1_len, qfs_hw_result_name(hw1), (unsigned)hw1,
        result.hw1_len, qfs_hw_result_name(hwpage), (unsigned)hwpage,
        result.hwpage_len);
    qemu_plugin_outs(b);
    g_byte_array_free(probe, TRUE);
}

static int qfs_verify_live_seam(enum NsQfsLiveSeam seam, uint32_t base)
{
    unsigned failed_index; const char *reason;
    const enum NsQfsLiveResult r = ns_qfs_verify_seam(NULL, qfs_read_word,
        &g_final_rom_plan, seam, base, &reason, &failed_index);
    if (r == NS_QFS_LIVE_OK) return 1;
    ns_qfs_freeze(&g_final_selection,
        r == NS_QFS_LIVE_UNAVAILABLE ? NS_QFS_UNAVAILABLE : NS_QFS_REJECT,
        reason);
    return 0;
}

static int qfs_bind_live_entry(void)
{
    return qfs_verify_live_seam(NS_QFS_SEAM_ENTRY, NS_QFS_LIVE_ENTRY);
}

/* Inventory only translation-authenticated, physically contiguous pages.
 * Failed vaddr reads never define holes and their byte-array length is ignored. */
static int qfs_discover_rom(void)
{
    uint8_t *rom = g_malloc(NS_QFS_ROM_SIZE);
    uint8_t *readable = g_malloc0(NS_QFS_ROM_PAGES);
    GByteArray *page = g_byte_array_new();
    struct NsQfsInventoryFailure read_failure = { 0 };
    const enum NsQfsRomResult ir = ns_qfs_inventory(page, qfs_translate_page,
        qfs_read_page, rom, readable, &g_final_rom_failed_page, &read_failure);
    int failed = ir != NS_QFS_ROM_OK;
    if (failed) {
        if (ir == NS_QFS_ROM_PAGE_READ)
            qfs_probe_first_page_read_failure(&read_failure);
        const char *reason = ir == NS_QFS_ROM_TRANSLATION_UNSTABLE ?
            "rom-page-translation-unstable" :
            ir == NS_QFS_ROM_PAGE_NONCONTIGUOUS ? "rom-page-noncontiguous" :
            ir == NS_QFS_ROM_PAGE_SHORT ? "rom-page-short" : "rom-page-read";
        ns_qfs_freeze(&g_final_selection, NS_QFS_UNAVAILABLE, reason);
    }
    if (!failed) {
        const enum NsQfsRomResult rr =
            ns_qfs_scan_rom(rom, readable, &g_final_rom_plan);
        if (rr == NS_QFS_ROM_AMBIGUOUS_ENTRY ||
            rr == NS_QFS_ROM_AMBIGUOUS_SCHEDULER)
            ns_qfs_freeze(&g_final_selection, NS_QFS_REJECT,
                          rr == NS_QFS_ROM_AMBIGUOUS_ENTRY ?
                              "ambiguous-entry-signature" :
                              "ambiguous-signature");
        else if (rr != NS_QFS_ROM_OK) {
            static const char *const reasons[] = {
                "none", "rom-no-extent", "rom-short-extent",
                "rom-multiple-runs", "rom-entry-not-found",
                "rom-entry-ambiguous", "scheduler-signature-not-found",
                "scheduler-signature-ambiguous", "rom-relocation-overflow"
            };
            ns_qfs_freeze(&g_final_selection, NS_QFS_UNAVAILABLE,
                          reasons[(unsigned)rr]);
        } else if (qfs_bind_live_entry()) {
            ns_qfs_discovered(&g_final_selection,
                g_final_rom_plan.live_decision, g_final_rom_plan.hash,
                g_final_rom_plan.live_decision, g_final_rom_plan.live_fast,
                g_final_rom_plan.live_full, g_final_rom_plan.live_cb,
                g_final_rom_plan.live_cb_after, g_final_rom_plan.cb_offset,
                g_final_rom_plan.live_mtsrr0, g_final_rom_plan.live_mtsrr1,
                g_final_rom_plan.live_rfi);
        }
    }
    g_byte_array_free(page, TRUE);
    g_free(readable); g_free(rom);
    return !failed && g_final_selection.status == NS_QFS_PENDING;
}

static void qfs_emit_row(unsigned index)
{
    const struct NsQfsRow *r = &g_final_selection.row[index];
    char b[512];
    snprintf(b, sizeof(b),
        "[QEMU-FINAL-SELECTION] row=%u generation=%u path=%s "
        "r30=%08x r31=%08x selected_tcb=%08x selected_cb=%08x "
        "raw_srr0=%08x raw_srr1=%08x spr_srr0=%08x spr_srr1=%08x "
        "resume_hash=%08x source_path_hash=%08x source=ROM-from-disk "
        "snapshot=on semantic-fields-only=1\n",
        index + 1u, r->generation,
        r->path == NS_QFS_PATH_FAST ? "fast" : "full", r->r30, r->r31,
        r->selected_tcb, r->selected_cb, r->raw_srr0, r->raw_srr1,
        r->spr_srr0, r->spr_srr1, r->resume_hash, g_final_source_path_hash);
    qemu_plugin_outs(b);
}

static void final_selection_exec_cb(unsigned int vcpu, void *udata)
{
    (void)vcpu;
    if (!g_final_selection_enabled ||
        g_final_selection.status == NS_QFS_REJECT ||
        g_final_selection.status == NS_QFS_UNAVAILABLE ||
        g_final_selection.status == NS_QFS_PASS) return;
    const uint32_t pc = (uint32_t)(uintptr_t)udata;
    resolve_regs();
    if (!g_final_selection.generation) {
        /* The scheduler runs inside the owned FE06 bridge, before its saved-R10
         * continuation can retire it.  Binding at DONE would miss the event;
         * only the already-authenticated active generation has authority. */
        if (!g_selector0_bridge.generation ||
            g_selector0_bridge.stage < NS_QS0B_ENTRY ||
            g_selector0_bridge.stage >= NS_QS0B_DONE) return;
        ns_qfs_owner(&g_final_selection, g_selector0_bridge.generation);
        if (!g_srr0 || !g_srr1)
            ns_qfs_freeze(&g_final_selection, NS_QFS_UNAVAILABLE,
                          "spr-handles");
        else
            qfs_discover_rom();
    }
    if (g_final_selection.status == NS_QFS_UNAVAILABLE) return;
    if (g_selector0_bridge.generation != g_final_selection.generation) {
        ns_qfs_freeze(&g_final_selection, NS_QFS_REJECT,
                      "owner-generation-changed"); return;
    }
    if (g_final_selection.phase != NS_QFS_WAIT_RESUME &&
        g_selector0_bridge.stage >= NS_QS0B_DONE) {
        ns_qfs_freeze(&g_final_selection, NS_QFS_REJECT,
                      "owner-ended-before-resume"); return;
    }

    if (pc == g_final_selection.decision &&
        g_final_selection.phase == NS_QFS_WAIT_DECISION) {
        if (!qfs_verify_live_seam(NS_QFS_SEAM_DECISION, pc)) return;
        uint32_t r30, r31;
        if (!read_reg32(g_r30, &r30) || !read_reg32(g_r31, &r31)) {
            ns_qfs_freeze(&g_final_selection, NS_QFS_UNAVAILABLE,
                          "decision-registers"); return;
        }
        ns_qfs_decision(&g_final_selection, r30, r31); return;
    }
    if (g_final_selection.phase == NS_QFS_WAIT_PATH) {
        if (pc == g_final_selection.decision + 4u ||
            pc == g_final_selection.decision + 8u ||
            pc == g_final_selection.decision + 12u) return;
        enum NsQfsLiveSeam path_seam;
        if (pc == g_final_selection.fast_target) path_seam = NS_QFS_SEAM_FAST_PATH;
        else if (pc == g_final_selection.full_target) path_seam = NS_QFS_SEAM_FULL_PATH;
        else {
            ns_qfs_freeze(&g_final_selection, NS_QFS_REJECT,
                          "path-word"); return;
        }
        if (!qfs_verify_live_seam(path_seam, pc)) return;
        if (!ns_qfs_path(&g_final_selection, pc)) {
            ns_qfs_freeze(&g_final_selection, NS_QFS_REJECT,
                          "actual-branch-target"); return;
        }
        if (g_final_selection.row[g_final_selection.rows].path == NS_QFS_PATH_FAST) {
            uint32_t memory_cb;
            const uint32_t tcb = g_final_selection.row[g_final_selection.rows].selected_tcb;
            if (!read_long(tcb + g_final_selection.cb_offset, &memory_cb)) {
                ns_qfs_freeze(&g_final_selection, NS_QFS_UNAVAILABLE,
                              "fast-tcb-cb-read"); return;
            }
            g_final_selection.row[g_final_selection.rows].selected_cb = memory_cb;
        }
        return;
    }
    if (pc == g_final_selection.cb_after &&
        g_final_selection.phase == NS_QFS_WAIT_CB) {
        uint32_t r6, memory_cb;
        const uint32_t tcb = g_final_selection.row[g_final_selection.rows].selected_tcb;
        if (!qfs_verify_live_seam(NS_QFS_SEAM_CB, pc - 4u)) return;
        if (!read_reg32(g_r6, &r6) ||
            !read_long(tcb + g_final_selection.cb_offset, &memory_cb)) {
            ns_qfs_freeze(&g_final_selection, NS_QFS_UNAVAILABLE,
                          "full-tcb-cb-read"); return;
        }
        ns_qfs_cb(&g_final_selection, r6, memory_cb); return;
    }
    if (pc == g_final_selection.mtsrr0 &&
        g_final_selection.phase == NS_QFS_WAIT_SRR0) {
        uint32_t r10;
        if (!qfs_verify_live_seam(NS_QFS_SEAM_MTSRR0, pc)) return;
        if (!read_reg32(g_r10, &r10)) {
            ns_qfs_freeze(&g_final_selection, NS_QFS_UNAVAILABLE, "r10-read"); return;
        }
        ns_qfs_raw_srr0(&g_final_selection, r10); return;
    }
    if (pc == g_final_selection.mtsrr1 &&
        g_final_selection.phase == NS_QFS_WAIT_SRR1) {
        uint32_t r11;
        if (!qfs_verify_live_seam(NS_QFS_SEAM_MTSRR1, pc)) return;
        if (!read_reg32(g_r11, &r11)) {
            ns_qfs_freeze(&g_final_selection, NS_QFS_UNAVAILABLE, "r11-read"); return;
        }
        ns_qfs_raw_srr1(&g_final_selection, r11); return;
    }
    if (pc == g_final_selection.rfi &&
        g_final_selection.phase == NS_QFS_WAIT_RFI) {
        uint32_t srr0, srr1;
        if (!qfs_verify_live_seam(NS_QFS_SEAM_RFI, pc)) return;
        if (!read_reg32(g_srr0, &srr0) || !read_reg32(g_srr1, &srr1)) {
            ns_qfs_freeze(&g_final_selection, NS_QFS_UNAVAILABLE,
                          "rfi-spr-read"); return;
        }
        ns_qfs_rfi(&g_final_selection, srr0, srr1); return;
    }
    if (g_final_selection.phase == NS_QFS_WAIT_RESUME) {
        int ok;
        const uint32_t hash = qfs_hash_window(pc, 16u, &ok);
        if (!ok) {
            ns_qfs_freeze(&g_final_selection, NS_QFS_UNAVAILABLE,
                          "resume-signature-read"); return;
        }
        const unsigned row = g_final_selection.rows;
        if (ns_qfs_resume(&g_final_selection, pc, hash)) qfs_emit_row(row);
    }
}

/* #1148 heap-diff step 2: one-shot dump of the oracle's provider+0x400..+0x780
 * region, the analog of NewSheep's [VM-LOOP-DUMP].  New's spin walks a 0x1a-stride
 * linked list here whose node bodies are ALL ZERO (never populated); this shows
 * what the WORKING boot puts in those nodes + where the list terminates. */
static int g_provider_loop_dumped;
static void ptch_dump_provider_loop(uint32_t provider)
{
    if (g_provider_loop_dumped) return;
    g_provider_loop_dumped = 1;
    if (!g_membuf) g_membuf = g_byte_array_new();
    g_byte_array_set_size(g_membuf, 0x380);
    if (!qemu_plugin_read_memory_vaddr(provider + 0x400u, g_membuf, 0x380) ||
        g_membuf->len < 0x380) {
        qemu_plugin_outs("[QEMU-VM-LOOP-DUMP] unreadable\n");
        return;
    }
    char *b = (char *)g_malloc(0x380 * 2 + 64);
    int n = snprintf(b, 0x380 * 2 + 64, "[QEMU-VM-LOOP-DUMP] base=%08x len=0380 bytes=",
                     provider + 0x400u);
    for (unsigned i = 0; i < 0x380u; ++i)
        n += snprintf(b + n, 0x380 * 2 + 64 - n, "%02x", g_membuf->data[i]);
    snprintf(b + n, 0x380 * 2 + 64 - n, "\n");
    qemu_plugin_outs(b);
    g_free(b);
}

static void ptch_provider_loop_receipt(uint32_t r24)
{
    /* Pair NewSheep's dynamic CF0-provider receipt by its service relation and
     * exact helper words, never by heap address. This records the first live
     * D6/D7 scan predicate only while the authenticated ptch payload executes. */
    if (!g_provider_loop_enabled || g_ptch.state != PTCH_PAYLOAD) return;
    /* The old form re-read the dynamic service relation on every DR sample.
     * Cache it only when the exact authenticated +76ec JSR supplies the same
     * relation below; otherwise this observer can manufacture a QEMU timeout. */
    if (!g_ptch.provider_valid) return;
    const uint32_t provider = g_ptch.provider;
    const int valid = 1;
    if (valid && r24 >= provider && (uint64_t)r24 < (uint64_t)provider + 0x600u) {
        ++g_ptch.provider_range_hits;
        if (g_ptch.provider_range_hits == 1) {
            uint16_t opcode = 0;
            uint32_t d0, d5, d6, d7, a0, a2, a4, sp;
            if (!read_word(r24 >= 2u ? r24 - 2u : r24, &opcode) ||
                !read_reg32(g_r8, &d0) || !read_reg32(g_r13, &d5) ||
                !read_reg32(g_r14, &d6) || !read_reg32(g_r15, &d7) ||
                !read_reg32(g_r16, &a0) || !read_reg32(g_r18, &a2) ||
                !read_reg32(g_r20, &a4) || !read_reg32(g_r1, &sp)) {
                ++g_ptch.read_fail;
                return;
            }
            char b[320];
            snprintf(b, sizeof(b),
                     "[QEMU-PTCH420] PROVIDER-RANGE provider=%08x r24=%08x opcode=%04x "
                     "d0=%08x d5=%08x d6=%08x d7=%08x a0=%08x a2=%08x a4=%08x sp=%08x\n",
                     provider, r24, opcode, d0, d5, d6, d7, a0, a2, a4, sp);
            qemu_plugin_outs(b);
        }
    }
    if (r24 != provider + 0x4cu) return;
    if (!valid) { ++g_ptch.provider_loop_rejects; return; }
    ++g_ptch.provider_loop_hits;
    if (g_ptch.provider_loop_hits != 1) return;
    uint32_t d5, d6, d7, a4, a6, limit, slot;
    if (!read_reg32(g_r13, &d5) || !read_reg32(g_r14, &d6) ||
        !read_reg32(g_r15, &d7) || !read_reg32(g_r20, &a4) ||
        !read_reg32(g_r22, &a6) || !read_long(a4 + 0x1cu, &limit) ||
        !read_long(a4 + 0x24u, &slot)) {
        ++g_ptch.read_fail; return;
    }
    char b[256];
    snprintf(b, sizeof(b),
             "[QEMU-PTCH420] PROVIDER-LOOP provider=%08x r24=%08x "
             "d5=%08x d6=%08x d7=%08x a4=%08x a6=%08x limit=%08x slot24=%08x\n",
             provider, r24, d5, d6, d7, a4, a6, limit, slot);
    qemu_plugin_outs(b);
}

static void ptch_provider_call_receipt(uint32_t pc, uint32_t r24, uint16_t opcode)
{
    /* Pair the exact payload JSR with its provider frame.  The pushed word is
     * the provider input; D0 is only the saved SR on this path, so observing
     * a provider visit without this frame would not establish causality. */
    if (!g_provider_loop_enabled || g_ptch.state != PTCH_PAYLOAD) return;
    uint32_t services, provider, a0, a2, sp;
    uint16_t w[8];
    static const uint16_t helper[] = { 0x4e56, 0x0000, 0x48e7, 0x0708,
                                       0x2a2e, 0x0008, 0x2878, 0x0b78 };
    if (!g_ptch.provider_call_active && pc != g_ptch.mp + 0x76ecu) return;
    if (g_ptch.provider_valid) provider = g_ptch.provider;
    else if (!read_long(0x0cf0u, &services) || !read_long(services + 0x4cu, &provider)) return;
    int valid = 1;
    for (unsigned i = 0; i < 8u; ++i)
        if (!read_word(provider + i * 2u, &w[i]) || w[i] != helper[i]) valid = 0;
    if (!valid) return;
    if (pc == g_ptch.mp + 0x76ecu && opcode == 0x4e90u &&
        read_reg32(g_r18, &a2) && read_reg32(g_r1, &sp) &&
        read_long(a2 + 0x4cu, &a0) && a0 == provider &&
        read_long(sp, &g_ptch.provider_call_arg)) {
        g_ptch.provider_call_sp = sp;
        g_ptch.provider_call_return = g_ptch.mp + 0x76eeu;
        g_ptch.provider = provider;
        g_ptch.provider_valid = 1;
        g_ptch.provider_call_active = 1;
        ++g_ptch.provider_call_calls;
        char b[192];
        snprintf(b, sizeof(b),
                 "[QEMU-PTCH420] PROVIDER-CALL armed provider=%08x sp=%08x arg=%08x return=%08x\n",
                 provider, sp, g_ptch.provider_call_arg, g_ptch.provider_call_return);
        qemu_plugin_outs(b);
    }
    if (!g_ptch.provider_call_active || r24 < provider ||
        (uint64_t)r24 >= (uint64_t)provider + 0x600u || !read_reg32(g_r1, &sp) ||
        sp + 4u != g_ptch.provider_call_sp || !read_long(sp, &a0) ||
        a0 != g_ptch.provider_call_return) return;
    uint32_t d0, d6, d7, a4;
    if (!read_reg32(g_r8, &d0) || !read_reg32(g_r14, &d6) ||
        !read_reg32(g_r15, &d7) || !read_reg32(g_r20, &a4)) { ++g_ptch.read_fail; return; }
    g_ptch.provider_call_active = 0;
    ++g_ptch.provider_call_entries;
    char b[288];
    snprintf(b, sizeof(b),
             "[QEMU-PTCH420] PROVIDER-CALL entry provider=%08x r24=%08x offset=%04x "
             "sp=%08x arg=%08x d0=%08x d6=%08x d7=%08x a4=%08x\n",
             provider, r24, r24 - provider, sp, g_ptch.provider_call_arg, d0, d6, d7, a4);
    qemu_plugin_outs(b);
    ptch_dump_provider_loop(provider);  /* #1148 heap-diff step 2 */
}

static void ptch_provider_wire_receipt(uint32_t pc)
{
    /* This is the last shared, payload-relative producer before NewSheep's
     * CF0-provider scan. Capture its ABI inputs once, so any later correction
     * can be tied to the producer rather than the scan's terminal loop. */
    static unsigned seen;
    if (!g_provider_loop_enabled || g_ptch.state != PTCH_PAYLOAD ||
        pc != g_ptch.mp + 0x76ecu || seen++) return;
    uint32_t d0, d5, d6, d7, a0, a2, a4, sp, field;
    if (!read_reg32(g_r8, &d0) || !read_reg32(g_r13, &d5) ||
        !read_reg32(g_r14, &d6) || !read_reg32(g_r15, &d7) ||
        !read_reg32(g_r16, &a0) || !read_reg32(g_r18, &a2) ||
        !read_reg32(g_r20, &a4) || !read_reg32(g_r1, &sp) ||
        !read_long(a4 + 0x12au, &field)) { ++g_ptch.read_fail; return; }
    char b[256];
    snprintf(b, sizeof(b),
             "[QEMU-PTCH420] PROVIDER-WIRE-ABI d0=%08x d5=%08x d6=%08x "
             "d7=%08x a0=%08x a2=%08x a4=%08x sp=%08x a4_plus12a=%08x\n",
             d0, d5, d6, d7, a0, a2, a4, sp, field);
    qemu_plugin_outs(b);
}

static void ptch_init_return_receipt(uint32_t pc, uint16_t opcode)
{
    /* These are the exact D0->D6 handoff sites after the paired range
     * initializers.  They name a producer result before the later provider
     * call consumes it; heap fields are printed only as run-local evidence. */
    if (!g_provider_loop_enabled || g_ptch.state != PTCH_PAYLOAD ||
        opcode != 0x3c00u || (pc != g_ptch.mp + 0x76b6u &&
                              pc != g_ptch.mp + 0x76ccu &&
                              pc != g_ptch.mp + 0x7782u)) return;
    uint32_t d0, d6, a6, owner = 0xffffffffu, owner_body = 0xffffffffu;
    if (!read_reg32(g_r8, &d0) || !read_reg32(g_r14, &d6) ||
        !read_reg32(g_r22, &a6)) { ++g_ptch.read_fail; return; }
    if (read_long(a6 + 8u, &owner)) read_long(owner, &owner_body);
    char b[256];
    snprintf(b, sizeof(b),
             "[QEMU-PTCH420] INIT-RETURN offset=%08x d0=%08x d6_before=%08x "
             "a6=%08x owner_handle=%08x owner_body=%08x\n",
             pc - g_ptch.mp, d0, d6, a6, owner, owner_body);
    qemu_plugin_outs(b);
}

static void ptch_record_vbl_pre_set(uint32_t pc)
{
    if (g_ptch.state != PTCH_PAYLOAD || pc != g_ptch.mp + 0x3b0eu)
        return;
    uint16_t vblq;
    if (!read_word(0x160u, &vblq)) { ++g_ptch.vbl_read_fail; return; }
    ++g_ptch.vbl_post_set;
    if (vblq & 0x4000u) ++g_ptch.vbl_pre_set;
    /* This is pre-execution state at the exact authenticated OR.W site. A
     * non-set value is the consumer-clear receipt; cadence alone proves none. */
    if (g_ptch.vbl_logs++ < 8u) {
        char b[160];
        snprintf(b, sizeof(b),
                 "[QEMU-PTCH420] VBL-PRE-SET sample=%u vblqueue=%04x bit4000=%u\n",
                 g_ptch.vbl_post_set, vblq, (vblq >> 14) & 1u);
        qemu_plugin_outs(b);
    }
}

static int read_prefix_hash(uint32_t addr, uint32_t extent, uint32_t *out)
{
    const uint32_t n = extent < PTCH_PREFIX_CAP ? extent : PTCH_PREFIX_CAP;
    if (!n) return 0;
    if (!g_membuf) g_membuf = g_byte_array_new();
    g_byte_array_set_size(g_membuf, n);
    if (!qemu_plugin_read_memory_vaddr(addr, g_membuf, n) || g_membuf->len < n)
        return 0;
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < n; ++i) { h ^= g_membuf->data[i]; h *= 16777619u; }
    *out = h;
    return 1;
}

static int readable_range(uint32_t addr, uint32_t bytes)
{
    /* Avoid wraparound and make every later dereference bounded by this
     * observer's own check.  This is a diagnostic validity guard, not a claim
     * that a numeric heap address is portable across the two machines. */
    return bytes && addr >= 0x1000u && (uint64_t)addr + bytes <= 0x20000000ull;
}

static void ptch_emit_byte_windows(void)
{
    /* The requested offsets are payload-relative, then checked against the
     * authenticated logical extent below.  That keeps this a content receipt,
     * not a portable-heap-address assumption, and gives the two engines one
     * bounded window to disassemble before naming a semantic divergence. */
    for (unsigned i = 0; i < g_ptch_byte_window_count; ++i) {
        const uint32_t off = g_ptch_byte_window[i];
        char b[PTCH_BYTE_WINDOW_SIZE * 2u + 96u];
        if (off > g_ptch.extent || g_ptch.extent - off < PTCH_BYTE_WINDOW_SIZE ||
            !readable_range(g_ptch.mp + off, PTCH_BYTE_WINDOW_SIZE)) {
            snprintf(b, sizeof(b),
                     "[QEMU-PTCH420] bytes offset=%08x unavailable=outside-authenticated-extent\n",
                     off);
            qemu_plugin_outs(b);
            continue;
        }
        if (!g_membuf) g_membuf = g_byte_array_new();
        g_byte_array_set_size(g_membuf, PTCH_BYTE_WINDOW_SIZE);
        if (!qemu_plugin_read_memory_vaddr(g_ptch.mp + off, g_membuf,
                                           PTCH_BYTE_WINDOW_SIZE) ||
            g_membuf->len < PTCH_BYTE_WINDOW_SIZE) {
            snprintf(b, sizeof(b), "[QEMU-PTCH420] bytes offset=%08x unavailable=read-failed\n", off);
            qemu_plugin_outs(b);
            ++g_ptch.read_fail;
            continue;
        }
        int n = snprintf(b, sizeof(b), "[QEMU-PTCH420] bytes offset=%08x hex=", off);
        for (unsigned j = 0; j < PTCH_BYTE_WINDOW_SIZE && n > 0 && (size_t)n + 3 < sizeof(b); ++j)
            n += snprintf(b + n, sizeof(b) - (size_t)n, "%02x", g_membuf->data[j]);
        snprintf(b + (n > 0 ? n : 0), sizeof(b) - (size_t)(n > 0 ? n : 0), "\n");
        qemu_plugin_outs(b);
    }
}

static void ptch_parse_byte_windows(void)
{
    const char *e = getenv("NS_QEMU_PTCH420_BYTE_WINDOWS");
    if (!e || !*e) return;
    while (*e && g_ptch_byte_window_count < PTCH_BYTE_WINDOW_CAP) {
        char *end;
        unsigned long value = strtoul(e, &end, 16);
        if (end == e || value > UINT32_MAX || (*end && *end != ',')) {
            qemu_plugin_outs("[QEMU-PTCH420] byte-windows rejected: want up to four comma-separated hex offsets\n");
            g_ptch_byte_window_count = 0;
            return;
        }
        g_ptch_byte_window[g_ptch_byte_window_count++] = (uint32_t)value;
        e = *end ? end + 1 : end;
    }
    if (*e) {
        qemu_plugin_outs("[QEMU-PTCH420] byte-windows rejected: more than four offsets\n");
        g_ptch_byte_window_count = 0;
        return;
    }
}

static void ptch_reject(const char *why)
{
    char b[160];
    ++g_ptch.reject;
    snprintf(b, sizeof(b), "[QEMU-PTCH420] reject state=%u reason=%s\n",
             g_ptch.state, why);
    qemu_plugin_outs(b);
    g_ptch.state = PTCH_IDLE;
}

static int ptch_handle_valid(uint32_t handle, uint32_t syszone, uint32_t *mp_out,
                             uint32_t *extent_out, uint32_t *hash_out)
{
    uint32_t mp, tag, extent, backlink, hash;
    if (!readable_range(handle, 4) || !read_long(handle, &mp) ||
        !readable_range(mp, 1) || mp < 12 || !readable_range(mp - 12, 12) ||
        !read_long(mp - 12, &tag) || !read_long(mp - 8, &extent) ||
        !read_long(mp - 4, &backlink) || (tag >> 24) != 0xabu ||
        syszone < 0x1000u || syszone >= handle ||
        backlink != handle - syszone || !readable_range(mp, extent) ||
        !read_prefix_hash(mp, extent, &hash))
        return 0;
    *mp_out = mp; *extent_out = extent; *hash_out = hash;
    return 1;
}

/* Every authenticated FE06 consumes an observed ordinal, even when its
 * arguments are unreadable. Only candidate/active-window snapshots pay the
 * allocation/byte reads; invalid values remain explicit, never synthetic zero. */
/* Timing/read overhead is bounded by callback stride, not by time until a
 * sample becomes due: leaving a due counter set would clock every callback in
 * a tight loop. Binding clocks and samples are NOT guest instruction counts. */
static int vmmap_now(uint64_t *now) {
    struct timespec ts;++g_vmmap_clock_calls;
    if(clock_gettime(CLOCK_MONOTONIC,&ts)!=0){++g_vmmap_clock_fail;if(g_vmmap.started)++g_vmmap.clock_errors;return 0;}
    *now=(uint64_t)ts.tv_sec*UINT64_C(1000000000)+(uint64_t)ts.tv_nsec;return 1;
}
static void vmmap_configure(const qemu_info_t *info) {
    const char *e=getenv("NS_QEMU_VM_EXECUTION_MAP");
    g_vmmap_enabled=e && !strcmp(e,"1");
    if(!g_vmmap_enabled)return;
    if(!g_vmcont_enabled || !info || !info->target_name || strcmp(info->target_name,"ppc") || !info->system_emulation ||
       info->system.smp_vcpus!=1 || info->system.max_vcpus!=1) {
        g_vmmap_enabled=0;
        qemu_plugin_outs("[QEMU-EXEC-MAP] UNARMABLE needs caller-continuation and ppc system smp=max_vcpus=1; nothing measured\n");
        return;
    }
    ns_exec_init(&g_vmmap,1);g_vmmap_pending=0;
    memset(g_vmmap_marker,0,sizeof(g_vmmap_marker));
    g_vmmap_candidates=g_vmmap_refused=g_vmmap_abandoned=g_vmmap_blind=0;
    g_vmmap_returns=g_vmmap_invalid_returns=g_vmmap_clock_calls=g_vmmap_clock_fail=g_vmmap_raw_fail=g_vmmap_raw_invalid=0;
    for(unsigned i=0;i<NS_EXEC_LANES;++i)g_vmmap_countdown[i]=1;
    qemu_plugin_outs("[QEMU-EXEC-MAP] ARMED read-only start=authenticated-survey-observed-return lanes=0:ALL-PPC-TB-entries-including-DR,1:arena-raw-r24-samples raw-not-canonical byte_window=pc-8..pc+8-exclusive ownership=UNKNOWN clock_stride=4096 sample_min_ns=100000000 time_and_content_cost=UNMEASURED no-forge=1\n");
}
static void vmmap_observe_return(uint32_t pc,uint16_t opcode) {
    uint32_t answer;uint64_t now;unsigned marker;
    if(!g_vmmap_enabled || !g_vmmap_pending)return;
    g_vmmap_pending=0;
    /* Even an unauthenticated FE06 is an ambiguous intervening event. Refusing
     * it loses coverage explicitly rather than assigning a new call's D0 to
     * this anchor. Outer read failures similarly cancel pending authority. */
    if(opcode==0xfe06u){++g_vmmap_abandoned;return;}
    if(!read_reg32(g_r8,&answer)){++g_vmmap_invalid_returns;return;}
    ++g_vmmap_returns;
    /* Beyond the marker cap preserve the loss count without an extra clock
     * read per return; the independent execution callbacks keep the map live. */
    if(g_vmmap.started && g_vmmap.marker_n==NS_EXEC_MARKERS){++g_vmmap.marker_overflow;return;}
    if(!vmmap_now(&now))return;
    if(!g_vmmap.started)ns_exec_start(&g_vmmap,now,1);
    marker=g_vmmap.marker_n;
    ns_exec_mark(&g_vmmap,now,g_vmmap_anchor_ordinal);
    if(g_vmmap.marker_n>marker) {
        g_vmmap_marker[marker].caller=g_vmmap_anchor.caller;
        g_vmmap_marker[marker].answer=answer;
        g_vmmap_marker[marker].exact=pc==g_vmmap_anchor.stub;
    }
}
static void vmmap_observe(unsigned lane,uint32_t pc,int pc_ok,int read_failed) {
    uint64_t now;struct NsExecKey key;
    if(!g_vmmap_enabled || !g_vmmap.started)return;
    ns_exec_witness(&g_vmmap,lane);
    if(lane==NS_EXEC_DR68K_RAW && !pc_ok) {
        if(read_failed)++g_vmmap_raw_fail;else ++g_vmmap_raw_invalid;
    }
    if(--g_vmmap_countdown[lane])return;
    g_vmmap_countdown[lane]=VMMAP_CLOCK_STRIDE;
    if(!vmmap_now(&now))return;
    if(now<g_vmmap.last_ns){++g_vmmap.clock_errors;return;}
    if(g_vmmap.have_sample[lane] && now-g_vmmap.last_sample_ns[lane]<VMMAP_SAMPLE_NS)return;
    memset(&key,0,sizeof(key));key.pc=pc;key.pc_ok=!!pc_ok;key.pc_read_failed=!!read_failed;
    /* Raw PCs carry no owner assertion. Bytes are read now, not at shutdown;
     * the same address may hold changed content later in this 512s window. */
    if(pc_ok && pc>=8 && pc<=UINT32_MAX-8) {
        key.bytes_ok=1;
        for(unsigned i=0;i<4;++i)if(!read_long(pc-8+i*4,&key.words[i]))key.bytes_ok=0;
        key.bytes_read_failed=!key.bytes_ok;
    }
    ns_exec_sample(&g_vmmap,now,lane,key);
}
static void vmmap_ppc_exec(unsigned int vcpu,void *udata) {
    (void)vcpu;vmmap_observe(NS_EXEC_PPC_CALLBACK,(uint32_t)(uintptr_t)udata,1,0);
}
static int vmmap_write(void *opaque,const char *line,size_t length) {
    (void)opaque;(void)length;qemu_plugin_outs(line);return 1;
}
static void vmmap_report(void) {
    uint64_t now;char b[1024];size_t bytes=0;
    if(!g_vmmap_enabled)return;
    /* QEMU invokes plugin atexit after vCPU work is quiescent. Unlike Sheep's
     * sigwait/atexit path, this owner handoff permits finalizing plain state.
     * Do not read registers or fabricate a final PC: pending tails stay unknown. */
    if(g_vmmap.started && vmmap_now(&now))ns_exec_finish(&g_vmmap,now);
    snprintf(b,sizeof(b),"[QEMU-EXEC-MAP] SOURCE end=QEMU-VCPU-QUIESCENT lanes=0:ALL-PPC-TB-entries-including-DR,1:arena-raw-r24 byte_window=pc-8..pc+8-exclusive candidates=%llu refused=%llu abandoned_fe06=%llu abandoned_blind_interval=%llu valid_return_observations=%llu invalid_return_reads=%llu clock_calls=%llu clock_failures=%llu raw_read_failures=%llu raw_invalid_values=%llu pending_anchor=%u\n",
        (unsigned long long)g_vmmap_candidates,(unsigned long long)g_vmmap_refused,
        (unsigned long long)g_vmmap_abandoned,(unsigned long long)g_vmmap_blind,
        (unsigned long long)g_vmmap_returns,(unsigned long long)g_vmmap_invalid_returns,
        (unsigned long long)g_vmmap_clock_calls,(unsigned long long)g_vmmap_clock_fail,(unsigned long long)g_vmmap_raw_fail,(unsigned long long)g_vmmap_raw_invalid,!!g_vmmap_pending);
    qemu_plugin_outs(b);
    for(unsigned i=0;i<g_vmmap.marker_n;++i) {
        snprintf(b,sizeof(b),"[QEMU-EXEC-MAP] ANCHOR marker=%u observed_ordinal=%llu caller=%08x answer=%08x return_observation=%s answer_causality=UNPROVEN\n",i,
            (unsigned long long)g_vmmap.marker[i].id,g_vmmap_marker[i].caller,g_vmmap_marker[i].answer,
            g_vmmap_marker[i].exact?"EXACT":"RELAXED");qemu_plugin_outs(b);
    }
    const int complete=ns_exec_report(&g_vmmap,vmmap_write,NULL,&bytes);
    snprintf(b,sizeof(b),"[QEMU-EXEC-MAP] OUTPUT formatter_complete=%d bytes=%zu transport_delivery=UNVERIFIED state_bytes=%zu\n",complete,bytes,sizeof(g_vmmap));
    qemu_plugin_outs(b);
}

static void vmcont_arrival(uint32_t sel, uint32_t stub) {
    struct NsContEvent e; uint32_t sp=0;
    memset(&e,0,sizeof(e));e.sel=sel;e.stub=stub;
    e.a0_ok=read_reg32(g_r16,&e.a0);
    if(!e.a0_ok) vmcont_loss(CONT_A0);
    const int candidate=sel==3 && e.a0_ok && e.a0==0x200fcu;
    if(candidate || ns_cont_collecting(&g_vmcont)) {
        e.caller_ok=read_reg32(g_r1,&sp) && read_long(sp,&e.caller);
        if(!e.caller_ok) vmcont_loss(CONT_CALLER);
        /* Original resource identity and CURRENT handle bounds are separate:
         * SetHandleSize may shrink the live allocation after the initial load. */
        const int identity=g_ptch.handles && g_ptch.extent==31776u &&
            g_ptch.prefix_hash==0xd5e69250u;
        const int handle_ok=identity && ptch_handle_valid(g_ptch.handle,g_ptch.syszone,
                                                        &e.base,&e.raw_extent,&e.prefix);
        /* The historical handle helper returns RAW block size. Only this
         * continuation snapshot converts Figment header/padding to logical
         * payload bytes; retaining raw metadata avoids silently changing the
         * legacy load identity or accepting a caller window in heap padding. */
        const int logical_ok=handle_ok && read_long(e.base-12,&e.raw_tag) &&
            ns_cont_logical_extent(e.raw_tag,e.raw_extent,&e.extent);
        e.owner_ok=logical_ok && ns_cont_owner(e.base,e.extent,e.prefix,
                                               e.caller,e.caller_ok);
        if(!e.owner_ok) vmcont_loss(CONT_OWNER);
        /* Readable unowned bytes remain explicit content, never owner evidence. */
        if(e.caller_ok && e.caller>=8 && readable_range(e.caller-8,16)) {
            e.bytes_ok=1;
            for(unsigned j=0;j<4;++j)
                if(!read_long(e.caller-8+j*4,&e.words[j])) e.bytes_ok=0;
        }
        if(!e.bytes_ok) vmcont_loss(CONT_BYTES);
        if(candidate && !ns_cont_anchor(&e) && g_vmcont_refusals++<8) {
            char b[320];
            snprintf(b,sizeof(b),"[QEMU-VM-CONT] REJECT caller_ok=%u owner_ok=%u bytes_ok=%u caller=%08x base=%08x extent=%u extent_unit=logical raw_tag=%08x raw_extent=%u prefix=%08x words=%08x,%08x,%08x,%08x\n",
                     e.caller_ok,e.owner_ok,e.bytes_ok,e.caller,e.base,e.extent,e.raw_tag,e.raw_extent,e.prefix,
                     e.words[0],e.words[1],e.words[2],e.words[3]);qemu_plugin_outs(b);
        }
    }
    if(g_vmmap_enabled) {
        if(g_vmmap_pending)++g_vmmap_abandoned;
        g_vmmap_pending=candidate && ns_cont_anchor(&e);
        if(candidate){++g_vmmap_candidates;if(!g_vmmap_pending)++g_vmmap_refused;}
        if(g_vmmap_pending){g_vmmap_anchor=e;g_vmmap_anchor_ordinal=g_vmcont.arrivals+1;}
    }
    ns_cont_arrival(&g_vmcont,e,candidate);
}

/* Keep a failed dynamic receipt diagnostically useful without accepting an
 * alternate heap convention.  Heap addresses are intentionally omitted: the
 * booleans distinguish a bad return frame from a header-layout disagreement
 * while preserving the content-only cross-rig comparison contract. */
static void ptch_handle_reject_shape(uint32_t handle, uint32_t syszone)
{
    uint32_t mp = 0, tag = 0, extent = 0, backlink = 0, hash = 0;
    const int handle_word = readable_range(handle, 4) && read_long(handle, &mp);
    const int mp_realm = handle_word && readable_range(mp, 1);
    const int header_realm = mp_realm && mp >= 12 && readable_range(mp - 12, 12);
    const int header_words = header_realm && read_long(mp - 12, &tag) &&
        read_long(mp - 8, &extent) && read_long(mp - 4, &backlink);
    const int tag_ok = header_words && (tag >> 24) == 0xabu;
    const int syszone_sane = syszone >= 0x1000u && syszone < handle;
    const int backlink_relative = syszone_sane && header_words &&
        backlink == handle - syszone;
    const int extent_realm = header_words && extent != 0 && readable_range(mp, extent);
    const int prefix = extent_realm && read_prefix_hash(mp, extent, &hash);
    char b[256];
    snprintf(b, sizeof(b),
             "[QEMU-PTCH420] handle-reject-shape handle_word=%u mp_realm=%u "
             "header_realm=%u header_words=%u tag_ok=%u syszone_sane=%u "
             "backlink_eq_handle_minus_syszone=%u "
             "extent_realm=%u prefix_read=%u\n",
             handle_word, mp_realm, header_realm, header_words, tag_ok,
             syszone_sane, backlink_relative, extent_realm, prefix);
    qemu_plugin_outs(b);
}

/* The JSR receipt has two independent stack predicates.  Keep their failure
 * shape separate so a plugin callback-boundary mistake cannot be mistaken for
 * a guest-side payload divergence; still disclose no heap or stack address. */
static void ptch_jsr_entry_reject_shape(uint32_t sp)
{
    uint32_t saved = 0;
    const int sp_restore = sp + 4u == g_ptch.jsr_sp;
    const int stack_word = readable_range(sp, 4) && read_long(sp, &saved);
    const int return_expected = stack_word && saved == g_ptch.loader + 0x20u;
    char b[192];
    snprintf(b, sizeof(b),
             "[QEMU-PTCH420] jsr-entry-reject-shape sp_restore=%u "
             "stack_word=%u return_eq_loader_plus20=%u\n",
             sp_restore, stack_word, return_expected);
    qemu_plugin_outs(b);
}

static unsigned selector_count(uint32_t selector)
{
    return selector == SEL_FLMP ? g_flmp_n : g_vm_n;
}

static void save_return(uint32_t d0, uint32_t a0, uint32_t pc)
{
    struct sample *dst;
    unsigned *count;
    if (g_pending.selector == SEL_FLMP) { dst = g_flmp; count = &g_flmp_n; }
    else { dst = g_vm; count = &g_vm_n; }
    if (*count < SAMPLE_CAP) {
        dst[*count].err = d0 & 0xffffu;
        dst[*count].attrs = a0;
        dst[*count].entry_pc = g_pending.continuation - 2u;
        dst[*count].return_pc = pc;
        ++*count;
        ++g_returns;
    }
    g_pending.active = 0;
}

static void gestalt_exec_cb(unsigned int vcpu, void *udata)
{
    (void)vcpu; (void)udata;
    if (!g_enabled || (g_flmp_n >= SAMPLE_CAP && g_vm_n >= SAMPLE_CAP)) return;
    resolve_regs();
    uint32_t d0, a0, pc;
    /* D0 is the cheap discriminator.  Avoid two additional plugin register
     * reads on virtually every emulated 68k instruction; they materially slow
     * a boot and add no evidence unless a target selector is live. */
    if (!read_reg32(g_r8, &d0)) { ++g_read_fail; return; }

    if (g_pending.active) {
        if (!read_reg32(g_r16, &a0) || !read_reg32(g_r24, &pc)) {
            ++g_read_fail; return;
        }
        if (pc != g_pending.continuation) g_pending.left_entry = 1;
        /* Some DR trap paths retain the continuation PC internally.  Require
         * either a visible excursion or a changed result register, then pair
         * only the identical continuation; an unrelated later Gestalt cannot
         * satisfy this pending call. */
        if (pc == g_pending.continuation &&
            (g_pending.left_entry || d0 != g_pending.entry_d0 ||
             a0 != g_pending.entry_a0)) {
            save_return(d0, a0, pc);
            return;
        }
    }

    if (g_pending.active || (d0 != SEL_FLMP && d0 != SEL_VM) ||
        selector_count(d0) >= SAMPLE_CAP) return;
    if (!read_reg32(g_r16, &a0) || !read_reg32(g_r24, &pc)) {
        ++g_read_fail; return;
    }
    if (pc < 2) return;
    uint16_t opcode;
    if (!read_word(pc - 2u, &opcode)) { ++g_read_fail; return; }
    if (opcode != GESTALT_TRAP) return;
    g_pending.active = 1;
    g_pending.left_entry = 0;
    g_pending.selector = d0;
    g_pending.continuation = pc;
    g_pending.entry_d0 = d0;
    g_pending.entry_a0 = a0;
    ++g_entries;
}

static int ptch_words(uint32_t pc)
{
    uint16_t w;
    static const uint16_t grammar[] = { 0x223c, 0x594f, 0x2f01, 0x3f00 };
    if (pc < 12) return 0;
    if (!read_word(pc - 12, &w) || w != grammar[0]) return 0;
    uint32_t type;
    if (!read_long(pc - 10, &type) || type != PTCH_TYPE) return 0;
    if (!read_word(pc - 6u, &w) || w != grammar[1]) return 0;
    if (!read_word(pc - 4u, &w) || w != grammar[2]) return 0;
    if (!read_word(pc - 2u, &w) || w != grammar[3]) return 0;
    return 1;
}

static int ptch_c5_origin(uint32_t loader)
{
    /* C5 is content-relative to this shared helper, so authenticate its ROM
     * grammar by relation, not by either engine's relocated heap address. */
    static const uint16_t c5_sig[] = {
        0x0838, 0x0005, 0x0b20, 0x6700, 0x00f2, 0x203c, 0x0000, 0x01a4
    };
    uint16_t w;
    if (loader < 0x286u) return 0;
    const uint32_t c5 = loader - 0x286u;
    for (unsigned i = 0; i < sizeof(c5_sig) / sizeof(c5_sig[0]); ++i)
        if (!read_word(c5 + i * 2u, &w) || w != c5_sig[i]) return 0;
    return read_word(c5 + 0x20u, &w) && w == 0x6100u &&
           read_word(c5 + 0x22u, &w) && w == 0x0264u;
}

/* Anchor the dispatch table on stub 0's exact byte signature, searched for in
 * a bounded window around the first authenticated candidate.  Content, not an
 * address: the same seven words were how Spike 21 located this wrapper on QEMU
 * without comparing PCs. */
static void vmsel_static_scan(uint32_t anchor);
static void vmsel_anchor_table(uint32_t near)
{
    static const uint16_t sig[7] = {0x226fu,0x0004u,0x206fu,0x0008u,0x7000u,0xfe06u,0x4e75u};
    const uint32_t lo = near > 0x1000u ? near - 0x1000u : 2u;
    const uint32_t hi = near + 0x1000u;
    for (uint32_t a = lo; a + 14u <= hi; a += 2u) {
        unsigned k = 0;
        for (; k < 7; ++k) {
            uint16_t w;
            if (!read_word(a + 2u * k, &w)) { vmcont_loss(CONT_AUTH); break; }
            if (w != sig[k]) break;
        }
        if (k != 7) continue;
        g_vmsel_anchor = a + 10u;      /* the $FE06 word of stub 0 */
        g_vmsel_anchored = 1;
        vmsel_static_scan(g_vmsel_anchor);
        return;
    }
}

/* Bound the SELECTOR VOCABULARY the engine can issue, from bytes.  The stub
 * table is NOT inside the ptch/420 payload (a first run proved that: zero
 * 70NN/fe06 pairs in the authenticated 31776-byte payload) -- it lives in the
 * separately allocated provider block the payload wires up.  So the table is
 * anchored DYNAMICALLY at the first $FE06 actually executed, and scanned in a
 * bounded window around it.  Every offset emitted is relative to that anchor,
 * never an absolute run-local heap address. */
static void vmsel_static_scan(uint32_t anchor)
{
    if (g_vmsel_static_done) return;
    g_vmsel_static_done = 1;
    /* Raw anchor-relative words of the table itself, so a reader can check by
     * eye whether a selector this census never reports even HAS an rts-shaped
     * stub -- i.e. whether its absence is the guest's or the instrument's. */
    {
        char b[128]; unsigned col = 0;
        qemu_plugin_outs("[QEMU-VMSEL] table-words anchor_rel -32..+384:\n");
        for (int32_t off = -32; off < 384; off += 2) {
            uint16_t w;
            if (!read_word((uint32_t)((int32_t)anchor + off), &w)) w = 0xdead;
            if (col == 0) { snprintf(b, sizeof(b), "[QEMU-VMSEL]  %+5d:", off);
                            qemu_plugin_outs(b); }
            snprintf(b, sizeof(b), " %04x", w); qemu_plugin_outs(b);
            if (++col == 8) { qemu_plugin_outs("\n"); col = 0; }
        }
        if (col) qemu_plugin_outs("\n");
    }
    const uint32_t lo = anchor > 0x1000u ? anchor - 0x1000u : 2u;
    const uint32_t hi = anchor + 0x1000u;
    for (uint32_t a = lo; a + 2u <= hi; a += 2u) {
        uint16_t w, prev, next;
        if (!read_word(a, &w)) { ++g_vmsel_static_readfail; continue; }
        if (w != 0xfe06u) continue;
        if (!read_word(a - 2u, &prev) || !read_word(a + 2u, &next)) {
            ++g_vmsel_static_readfail; continue;
        }
        (void)next;   /* stubs 0x0a/0x0b store the result before their rts */
        if ((prev & 0xff00u) != 0x7000u) continue;
        if (g_vmsel_static_n >= VMSEL_STATIC_CAP) { ++g_vmsel_static_overflow; continue; }
        g_vmsel_static_off[g_vmsel_static_n] = a - anchor;   /* anchor-relative */
        g_vmsel_static_sel[g_vmsel_static_n] = prev & 0x00ffu;
        ++g_vmsel_static_n;
    }
}

static void vmsel_census(uint32_t pc, uint32_t r24, uint16_t opcode)
{
    if (!g_vmsel_enabled) return;
    /* EDGE-DETECT.  The DR advances its 68k PC only after the trap RETURNS, so
     * r24 stays pinned at <stub>+2 across every arena block the NanoKernel call
     * runs through.  Sampling per block head would therefore count one 68k
     * instruction thousands of times.  Only a CHANGE of the 68k PC is an
     * event. */
    if (pc == g_vmsel_last_pc) return;
    const uint32_t prev_pc = g_vmsel_last_pc;
    g_vmsel_last_pc = pc;
    vmmap_observe_return(pc,opcode);
    if (g_ptch.state == PTCH_DONE) ++g_vmsel_edges_done;
    if (g_vmsel_pending) {
        /* THIS edge is the first one after the trap, whatever its PC: the DR has
         * advanced its 68k PC, so the NanoKernel call has returned. */
        const int exact = (pc == g_vmsel_pending_pc);
        uint32_t d0;
        if (read_reg32(g_r8, &d0)) {
            if(g_vmcont_enabled) ns_cont_return(&g_vmcont,
                exact?NS_CONT_SAMPLE_EXACT:NS_CONT_SAMPLE_RELAXED,d0);
            if (exact) {
                struct vmsel_row *r = &g_vmsel[g_vmsel_pending_idx];
                if (!r->rets) r->first_ret = d0;
                r->last_ret = d0; ++r->rets;
            }
            if (g_vmtrail_enabled) {
                ns_trail_return(&g_vmtrail, d0);
                if (!exact) ++g_vmtrail_return_inexact;
            }
            if (g_vmret_enabled) {
                ns_vm_ret_return(&g_vmret_relaxed, d0);
                if (exact) ns_vm_ret_return(&g_vmret_exact, d0);
                else       ns_vm_ret_abandon(&g_vmret_exact);
            }
        } else {
            ++g_vmsel_read_fail;
            if(g_vmcont_enabled) { vmcont_loss(CONT_ANSWER);
                ns_cont_return(&g_vmcont,NS_CONT_UNREADABLE,0); }
            if (g_vmtrail_enabled) {
                ++g_vmtrail_return_failed;
                ns_trail_finish(&g_vmtrail);
            }
            if (g_vmret_enabled) {
                ns_vm_ret_abandon(&g_vmret_relaxed);
                ns_vm_ret_abandon(&g_vmret_exact);
            }
        }
        g_vmsel_pending = 0;
    }
    (void)prev_pc;
    /* Offered on consecutive-distinct raw fetch pointers, even after PTCH_DONE.
     * This shares the census's sampled lane, with its explicit missed-call limit. */
    if (g_vmtrail_enabled && g_vmtrail.open) {
        ++g_vmtrail_steps;
        const int slot = g_vmtrail.open_slot;
        const unsigned before = slot >= 0 ? g_vmtrail.pred[slot / NS_TRAIL_SLOTS].occ[slot % NS_TRAIL_SLOTS].n : 0;
        ns_trail_step(&g_vmtrail, r24);
        if (slot >= 0 && before < 128 &&
            g_vmtrail.pred[slot / NS_TRAIL_SLOTS].occ[slot % NS_TRAIL_SLOTS].n > before) {
            /* Read at observation time: shutdown memory can be remapped/freed.
             * A window is raw bytes around a fetch position, not a disassembly. */
            char b[256];
            uint32_t words[4] = {0};
            int ok = r24 >= 8;
            for (unsigned j = 0; j < 4 && ok; ++j)
                ok = read_long(r24 - 8 + j * 4, &words[j]);
            snprintf(b, sizeof(b), "[QEMU-VM-TRAIL] BYTES pred=%u occ=%u index=%u raw=%08x start=%08x readable=%d words=%08x,%08x,%08x,%08x\n",
                     slot / NS_TRAIL_SLOTS,slot % NS_TRAIL_SLOTS,before,r24,r24-8,ok,words[0],words[1],words[2],words[3]);
            qemu_plugin_outs(b);
        }
    }
    if (opcode != 0xfe06u) return;
    /* CONTENT AUTHENTICATION.  A bare fe06 word can be anything the DR happens
     * to walk over; the VM engine's dispatch stubs have one exact shape:
     *     moveq #<selector>,d0 ; $FE06 ; rts
     * Require all three words AND require the live d0 to equal the encoded
     * immediate.  Without this the census collects noise: a first run that
     * only matched the fe06 word reported 64 distinct "selectors" plus 129,577
     * overflows, all from a single non-stub address. */
    /* CONTENT AUTHENTICATION, in three parts, each of which a discarded run
     * proved necessary:
     *  (a) the word before the trap is `moveq #N,d0` and the live d0 EQUALS N.
     *      Matching the bare fe06 word alone collected 129,577 distinct
     *      "selectors" from a single address at which r24 is not a 68k PC.
     *  (b) the site lies inside the dispatch table, anchored by the exact
     *      stub-0 byte signature 226f 0004 206f 0008 7000 fe06 4e75.
     *  (c) an `rts` after the trap is NOT required.  Requiring it silently
     *      dropped selectors 0x0a and 0x0b, whose stubs store the result
     *      (`fe06 ; movea.l $8(a7),a1 ; move.l d0,(a1) ; rts`).  0x0a is the
     *      busiest selector on our own arm, so that filter would have
     *      manufactured the headline difference. */
    uint16_t prev;
    if (!read_word(pc - 2u, &prev)) { ++g_vmsel_read_fail; vmcont_loss(CONT_AUTH); return; }
    if ((prev & 0xff00u) != 0x7000u) { ++g_vmsel_unshaped; return; }
    uint32_t d0;
    if (!read_reg32(g_r8, &d0)) { ++g_vmsel_read_fail; vmcont_loss(CONT_AUTH); return; }
    if (d0 != (uint32_t)(prev & 0x00ffu)) { ++g_vmsel_d0_mismatch; return; }
    if (!g_vmsel_anchored) vmsel_anchor_table(pc);
    if (!g_vmsel_anchored) { ++g_vmsel_unanchored; return; }
    if (pc + 0x40u < g_vmsel_anchor || pc > g_vmsel_anchor + 0x400u) {
        ++g_vmsel_offtable; return;
    }
    const uint32_t sel = d0;
    if(g_vmcont_enabled) vmcont_arrival(sel,r24);
    unsigned i;
    for (i = 0; i < g_vmsel_n; ++i)
        if (g_vmsel[i].selector == sel && g_vmsel[i].stub_off == pc - g_vmsel_anchor) break;
    if (i == g_vmsel_n) {
        if (g_vmsel_n >= VMSEL_CAP) { ++g_vmsel_overflow; return; }
        g_vmsel[i].selector = sel;
        g_vmsel[i].stub_off = pc - g_vmsel_anchor;
        g_vmsel[i].calls = 0; g_vmsel[i].rets = 0; g_vmsel[i].calls_after_done = 0;
        g_vmsel[i].after_payload_return = g_ptch.payload_returns ? 1u : 0u;
        g_vmsel[i].first_seq = ++g_vmsel_seq;
        /* Snapshot BEFORE ++g_vmsel_n so vmsel_calls_for() cannot see this
         * half-built row, and before this call is counted, so the numbers read
         * "work completed strictly before the first issue". */
        g_vmsel[i].first_at_total_calls = g_vmsel_total_calls;
        g_vmsel[i].first_at_sel8  = vmsel_calls_for(8);
        g_vmsel[i].first_at_sel3  = vmsel_calls_for(3);
        g_vmsel[i].first_at_sel10 = vmsel_calls_for(10);
        g_vmsel[i].first_at_sel19 = vmsel_calls_for(19);
        g_vmsel[i].first_at_sel2  = vmsel_calls_for(2);
        g_vmsel[i].first_at_edges_done = g_vmsel_edges_done;
        g_vmsel[i].first_at_ms = vmsel_now_ms() - g_vmsel_t0_ms;
        g_vmsel[i].first_ptch_state = (unsigned)g_ptch.state;
        ++g_vmsel_n;
        /* Emit immediately as well as at atexit: an ordering claim should be
         * readable in the log STREAM, interleaved with the ptch/landmark lines,
         * not only in an end-of-run table that a crashed run would never print. */
        {
            char ob[256];
            snprintf(ob, sizeof(ob),
                     "[QEMU-VMSEL] FIRST-ISSUE selector=%u (0x%02x) rank=%u "
                     "at_total_fe06_calls=%llu at_sel8=%llu at_sel3=%llu "
                     "at_sel10=%llu at_sel19=%llu at_sel2=%llu "
                     "at_post_done_edges=%llu ptch_state=%u t_ms=%llu\n",
                     sel, sel, g_vmsel[i].first_seq,
                     (unsigned long long)g_vmsel[i].first_at_total_calls,
                     (unsigned long long)g_vmsel[i].first_at_sel8,
                     (unsigned long long)g_vmsel[i].first_at_sel3,
                     (unsigned long long)g_vmsel[i].first_at_sel10,
                     (unsigned long long)g_vmsel[i].first_at_sel19,
                     (unsigned long long)g_vmsel[i].first_at_sel2,
                     (unsigned long long)g_vmsel[i].first_at_edges_done,
                     g_vmsel[i].first_ptch_state,
                     (unsigned long long)g_vmsel[i].first_at_ms);
            qemu_plugin_outs(ob);
        }
    }
    ++g_vmsel_total_calls;
    ++g_vmsel[i].calls;
    if (g_vmwalk_enabled) {
        /* a0 (68k A0, PPC r16) is the page argument the stub passes through.  A
         * failed read is NOT recorded as page 0: a fabricated 0 would break a run
         * and manufacture exactly the boundary this measures. */
        uint32_t wa0 = 0, wd1 = 0;
        if (read_reg32(g_r16, &wa0)) {
            (void)read_reg32(g_r9, &wd1);
            const uint64_t wms = vmsel_now_ms() - g_vmsel_t0_ms;
            for (unsigned k = 0; k < VMWALK_N; ++k)
                ns_vm_walk_record(&g_vmwalk[k], sel, wd1, wa0, wms, r24);
            if (sel == 7u && !g_vmwalk_sel7_seen) {
                g_vmwalk_sel7_seen = 1;
                g_vmwalk_sel7_at_sel3_calls = g_vmwalk[0].calls;
                g_vmwalk_sel7_at_sel3_runs  = g_vmwalk[0].runs;
                g_vmwalk_sel7_at_sel3_end   = g_vmwalk[0].open
                        ? g_vmwalk[0].cur.end_a0 : 0u;
                g_vmwalk_sel7_at_sel3_max   = g_vmwalk[0].a0_max;
                g_vmwalk_sel7_at_total_calls = g_vmsel_total_calls;
                {
                    char wb[320];
                    snprintf(wb, sizeof(wb),
                             "[QEMU-VM-WALK] SEL7-FIRST at sel3_calls=%llu sel3_runs=%llu "
                             "sel3_open_end=%08x sel3_a0_max=%08x total_fe06=%llu\n",
                             (unsigned long long)g_vmwalk_sel7_at_sel3_calls,
                             (unsigned long long)g_vmwalk_sel7_at_sel3_runs,
                             g_vmwalk_sel7_at_sel3_end, g_vmwalk_sel7_at_sel3_max,
                             (unsigned long long)g_vmwalk_sel7_at_total_calls);
                    qemu_plugin_outs(wb);
                }
            }
        } else ++g_vmsel_read_fail;
    }
    if (g_ptch.payload_returns) ++g_vmsel[i].calls_after_return;
    if (g_ptch.state == PTCH_DONE) ++g_vmsel[i].calls_after_done;
    if (g_vmret_enabled) {
        /* a0 is read here for the SAME reason the walk trace reads it: an answer
         * is only content attached to the page that was asked about.  A failed
         * read opens no pair rather than filing a fabricated page 0. */
        uint32_t ra0 = 0;
        if (read_reg32(g_r16, &ra0)) {
            const uint64_t rms = vmsel_now_ms() - g_vmsel_t0_ms;
            ns_vm_ret_arrival(&g_vmret_exact, sel, ra0, rms);
            ns_vm_ret_arrival(&g_vmret_relaxed, sel, ra0, rms);
        } else ++g_vmsel_read_fail;
    }
    if (g_vmtrail_enabled) {
        uint32_t ta0, tsp, caller = 0;
        if (read_reg32(g_r16, &ta0)) {
            const int ok = read_reg32(g_r1, &tsp) && read_long(tsp, &caller);
            if (sel == 3 && (ta0 == 0x200fd || ta0 == 0x200fc)) {
                uint32_t current_hash = 0;
                const int hash_ok = read_prefix_hash(g_ptch.mp, g_ptch.extent, &current_hash);
                char b[256];
                snprintf(b,sizeof(b),"[QEMU-VM-TRAIL] OWNER a0=%08x base=%08x extent=%u prefix_read=%d prefix_now=%08x prefix_at_load=%08x caller=%08x\n",ta0,g_ptch.mp,g_ptch.extent,hash_ok,current_hash,g_ptch.prefix_hash,caller);
                qemu_plugin_outs(b);
            }
            ns_trail_arrival(&g_vmtrail, sel, ta0, r24, caller, ok,
                            g_vmsel_total_calls, vmsel_now_ms() - g_vmsel_t0_ms);
        } else {
            ++g_vmsel_read_fail;
            ns_trail_finish(&g_vmtrail);
        }
    }
    g_vmsel_pending = 1; g_vmsel_pending_pc = r24; g_vmsel_pending_idx = i;
}

static void ptch_exec_cb(unsigned int vcpu, void *udata)
{
    (void)vcpu; (void)udata;
    if (!g_ptch_enabled) return;
    /* #1166: the dwell window can outlive the ptch state machine (the
     * organic Gestalt that ends it fires while StartVM's worker is still
     * inside its unmask).  Stopping at PTCH_DONE truncated the instrument
     * and manufactured a false "the rts never executes"; keep polling. */
    /* #1300: the $FE06 selector census must NOT stop here.  PTCH_DONE fires at
     * the organic Gestalt('vm  ') result, which is VM bring-up -- long before
     * Finder.  With this early return in force the census measured only the
     * bring-up window, so "selector 7 was never issued" was a statement about
     * ~4 seconds of a 180-second boot while reading as a statement about the
     * run.  That is the same wrong-window false zero #1340 caught on the
     * SheepShaver side.  When the census is armed, keep polling to the end and
     * let the per-row post-DONE counters and the edge witness say which window
     * each number belongs to. */
    if (g_ptch.state == PTCH_DONE && !g_vmsel_enabled &&
        !(g_dwell_enabled && !g_dw.finished) &&
        !(g_semantic_enabled && !g_sem.finished))
        return;
    /* The fast bridge receiver has a dynamically authenticated C5 stack page.
     * Stop the broad r24 polling after that point; it is not required to observe
     * the three pinned PPC instructions and otherwise turns this narrow oracle
     * question back into a serial whole-DR trace. */
    if (g_fast_bridge && g_ptch.state == PTCH_PAYLOAD) return;
    resolve_regs();
    if(g_vmcont_enabled) ++g_vmcont_attempts;
    uint32_t d0, a0, sp, r24;
    /* A translated arena block can be observed before QEMU exposes the DR
     * register set.  Before a candidate exists that is irrelevant noise, not
     * a failed C5 receipt; every read after authentication remains counted. */
    const int raw_read_ok=read_reg32(g_r24,&r24);
    if (!raw_read_ok || r24 < 2) {
        vmmap_observe(NS_EXEC_DR68K_RAW,0,0,!raw_read_ok);vmcont_loss(CONT_R24);return;
    }
    vmmap_observe(NS_EXEC_DR68K_RAW,r24,1,0);
    if(g_vmcont_enabled) ns_cont_step(&g_vmcont,r24);
    const uint32_t pc = r24 - 2u;
    uint16_t opcode, next;
    if (!read_word(pc, &opcode)) { vmcont_loss(CONT_OPCODE); return; }
    if (!read_word(r24, &next)) { vmcont_loss(CONT_NEXT); return; }

    ptch_record_offset(r24);
    dw_record(r24);
    sem_record(r24);
    vmsel_census(pc, r24, opcode);
    ptch_selector0_arm(pc, r24, opcode, next);
    ptch_record_a0_byte(pc, opcode);
    ptch_record_postinit_offset(pc, r24);
    ptch_record_landmark(pc, opcode, next);
    ptch_record_c5_stack_bridge(pc);
    ptch_inner_call_receipt(pc, opcode);
    ptch_record_vbl_pre_set(pc);
    ptch_init_return_receipt(pc, opcode);
    ptch_provider_wire_receipt(pc);
    ptch_provider_call_receipt(pc, r24, opcode);
    ptch_provider_loop_receipt(r24);
    if (g_provider_loop_enabled && g_ptch.provider_valid &&
        r24 >= g_ptch.provider + 0x600u && r24 < g_ptch.provider + 0x800u) {
        if (!g_ptch.list_region_hits) g_ptch.list_region_lo = g_ptch.list_region_hi = r24;
        else { if (r24 < g_ptch.list_region_lo) g_ptch.list_region_lo = r24;
               if (r24 > g_ptch.list_region_hi) g_ptch.list_region_hi = r24; }
        ++g_ptch.list_region_hits;
    }

    if (g_ptch.state == PTCH_GETRESOURCE && pc == g_ptch.loader + 14u) {
        if (!read_reg32(g_r1, &sp) || sp != g_ptch.get_sp + 6u ||
            !readable_range(sp, 4) || !read_long(sp, &g_ptch.handle)) {
            ptch_reject("getresource-return-frame"); return;
        }
        if (!g_ptch.handle) { ptch_reject("getresource-nil"); return; }
        if (!read_long(0x2a6u, &g_ptch.syszone) ||
            !ptch_handle_valid(g_ptch.handle, g_ptch.syszone,
                               &g_ptch.mp, &g_ptch.extent,
                               &g_ptch.prefix_hash)) {
            ptch_handle_reject_shape(g_ptch.handle, g_ptch.syszone);
            ptch_reject("handle-header-backlink-extent-hash-syszone"); return;
        }
        ++g_ptch.handles;
        g_ptch.state = PTCH_HAVE_HANDLE;
        qemu_plugin_outs("[QEMU-PTCH420] handle authenticated identity=extent+prefix-hash\n");
        ptch_emit_byte_windows();
        return;
    }

    if (g_ptch.state == PTCH_JSR_PENDING && pc == g_ptch.mp) {
        if (!read_reg32(g_r1, &sp) || !readable_range(sp, 4) ||
            !read_long(sp, &g_ptch.payload_return) ||
            g_ptch.payload_return != g_ptch.loader + 0x20u) {
            ptch_jsr_entry_reject_shape(sp);
            ptch_reject("jsr-entry-saved-return"); return;
        }
        /* QEMU's instruction callback sees the saved return word but not the
         * expected PPC r1 delta at this nested 68k seam.  The exact saved
         * continuation remains mandatory; record rather than reject the
         * nonportable callback-boundary detail. */
        if (sp + 4u != g_ptch.jsr_sp)
            qemu_plugin_outs("[QEMU-PTCH420] jsr-entry stack-delta=UNAVAILABLE saved-return=exact\n");
        ++g_ptch.entries;
        g_ptch.payload_sp = sp;
        g_ptch.state = PTCH_PAYLOAD;
        qemu_plugin_outs("[QEMU-PTCH420] jsr-a0 entry authenticated saved-return=loader+20\n");
        return;
    }

    if (g_ptch.state == PTCH_PAYLOAD && pc == g_ptch.loader + 0x20u) {
        if (!read_reg32(g_r1, &sp) || sp != g_ptch.payload_sp + 4u) {
            ptch_reject("payload-return-stack"); return;
        }
        ++g_ptch.payload_returns;
        g_ptch.state = PTCH_IDLE;
        qemu_plugin_outs("[QEMU-PTCH420] payload return authenticated; awaiting organic vm Gestalt\n");
        if (g_dwell_enabled) {
            /* The worker whose rts is +0x78f8 sits BELOW this return on the
             * stack, so this authenticated return is a hard upper bound on the
             * dwell even if the rts fetch itself is never observed. */
            g_dw.t_return_us = g_get_monotonic_time();
            char db[256];
            snprintf(db, sizeof(db),
                     "[QEMU-DWELL] payload-return t=%.6f (hard UPPER BOUND on any "
                     "open dwell window)\n", (double)g_dw.t_return_us / 1e6);
            qemu_plugin_outs(db);
        }
        return;
    }

    if (g_ptch.state == PTCH_VM_PENDING && pc != g_ptch.vm_continuation)
        g_ptch.vm_left = 1;
    if (g_ptch.state == PTCH_VM_PENDING && pc == g_ptch.vm_continuation) {
        if (!read_reg32(g_r8, &d0) || !read_reg32(g_r16, &a0)) {
            ++g_ptch.read_fail; return;
        }
        if (!g_ptch.vm_left && d0 == SEL_VM && a0 == g_ptch.vm_entry_a0)
            return;
        ++g_ptch.vm_results;
        /* Semantic admission needs the organic post-payload VM Gestalt, not
         * merely a matching ptch image.  The low word is the Mac OS error;
         * both capability bits distinguish active file-backed VM. */
        g_sem.vm_success = (d0 & 0xffffu) == 0u &&
            (a0 & 1u) != 0u && (a0 & 8u) != 0u;
        g_ptch.state = PTCH_DONE;
        char b[192];
        snprintf(b, sizeof(b),
                 "[QEMU-PTCH420] vm-result err=%04x attrs=%08x vm_present=%u file_mapping_on=%u\n",
                 d0 & 0xffffu, a0, d0 == 0 && (a0 & 1u) != 0,
                 d0 == 0 && (a0 & 8u) != 0);
        qemu_plugin_outs(b);
        return;
    }

    if (g_ptch.state == PTCH_HAVE_HANDLE && pc == g_ptch.loader + 0x1eu &&
        opcode == 0x4e90u && next == 0x4cdfu) {
        uint32_t mp, extent, hash, syszone;
        if (!read_reg32(g_r16, &a0) || a0 != g_ptch.mp ||
            !read_long(0x2a6u, &syszone) || syszone != g_ptch.syszone ||
            !ptch_handle_valid(g_ptch.handle, syszone, &mp, &extent, &hash) ||
            mp != g_ptch.mp || extent != g_ptch.extent || hash != g_ptch.prefix_hash ||
            !read_reg32(g_r1, &g_ptch.jsr_sp)) {
            ptch_reject("jsr-a0-revalidation"); return;
        }
        ++g_ptch.jsr;
        g_ptch.state = PTCH_JSR_PENDING;
        return;
    }

    if (g_ptch.payload_returns && g_ptch.state == PTCH_IDLE &&
        opcode == GESTALT_TRAP && read_reg32(g_r8, &d0) && d0 == SEL_VM) {
        if (!read_reg32(g_r16, &g_ptch.vm_entry_a0)) {
            ++g_ptch.read_fail; return;
        }
        ++g_ptch.vm_calls;
        g_ptch.vm_continuation = pc + 2u;
        g_ptch.vm_left = 0;
        g_ptch.state = PTCH_VM_PENDING;
        return;
    }

    /* After the authenticated payload return, this state machine has one job:
     * see the first organic VM query.  Do not let a later Resource Manager
     * request overwrite that causal edge. */
    if (g_ptch.payload_returns) return;

    if (g_ptch.state != PTCH_IDLE || opcode != GET_RESOURCE_TRAP ||
        !ptch_words(pc) || g_ptch.attempts >= PTCH_ATTEMPT_CAP) return;
    if (!read_reg32(g_r1, &sp)) { ++g_ptch.read_fail; return; }
    uint32_t type;
    uint16_t id;
    if (!readable_range(sp, 6) || !read_word(sp, &id) ||
        !read_long(sp + 2u, &type) || type != PTCH_TYPE || id != 420u ||
        !ptch_c5_origin(pc - 12u)) return;
    ++g_ptch.attempts;
    ++g_ptch.getresource;
    g_ptch.get_sp = sp;
    g_ptch.loader = pc - 12u;
    g_ptch.state = PTCH_GETRESOURCE;
    qemu_plugin_outs("[QEMU-PTCH420] getresource ptch/420 dynamic-grammar+stack authenticated\n");
}

static void exec_cb(unsigned int vcpu, void *udata)
{
    if (g_enabled) gestalt_exec_cb(vcpu, udata);
    if (g_ptch_enabled) {
        selector0_continuation_cb((uint32_t)(uintptr_t)udata);
        ptch_exec_cb(vcpu, udata);
    }
}

static void tb_trans_cb(qemu_plugin_id_t id, struct qemu_plugin_tb *tb)
{
    (void)id;
    if (!g_enabled && !g_ptch_enabled && !g_final_selection_enabled) return;
    size_t n = qemu_plugin_tb_n_insns(tb);
    if (!n) return;
    struct qemu_plugin_insn *insn = qemu_plugin_tb_get_insn(tb, 0);
    /* Register reads are expensive.  The exact Apple DR core owns this PPC
     * arena; outside it r24/r8/r16 are ordinary native GPRs and cannot be a
     * 68k Gestalt observation.  Filtering at translation time keeps the
    * diagnostic bounded enough to reach Finder without changing semantics. */
    uint64_t block_pc = qemu_plugin_insn_vaddr(insn);
    if(g_vmmap_enabled)
        qemu_plugin_register_vcpu_insn_exec_cb(insn,vmmap_ppc_exec,
            QEMU_PLUGIN_CB_NO_REGS,(void *)(uintptr_t)block_pc);
    const int arena_block = !(block_pc < 0x68060000u ||
                              block_pc >= 0x68070000u);
    if (arena_block)
        qemu_plugin_register_vcpu_insn_exec_cb(insn, exec_cb,
                                                QEMU_PLUGIN_CB_R_REGS,
                                                (void *)(uintptr_t)block_pc);
    if (g_final_selection_enabled) {
        /* Every translated PPC instruction is registered only for this
         * explicit oracle run.  The callback itself remains inert until the
         * chain-owned selector-0 native entry mints its generation. */
        for (size_t i = 0; i < n; ++i) {
            insn = qemu_plugin_tb_get_insn(tb, i);
            const uint64_t pc = qemu_plugin_insn_vaddr(insn);
            qemu_plugin_register_vcpu_insn_exec_cb(insn, final_selection_exec_cb,
                QEMU_PLUGIN_CB_R_REGS, (void *)(uintptr_t)pc);
        }
    }
    static const uint32_t selector0_sites[] = {
        0x00f18640u, 0x00f18c28u, 0x00f18c2cu, 0x00f187bcu,
        0x00f187c0u, 0x00f187c8u, 0x00f18800u
    };
    for (size_t i = 0; i < n; ++i) {
        insn = qemu_plugin_tb_get_insn(tb, i);
        const uint64_t pc = qemu_plugin_insn_vaddr(insn);
        for (unsigned j = 0; j < sizeof(selector0_sites) / sizeof(selector0_sites[0]); ++j)
            if (pc == selector0_sites[j])
                qemu_plugin_register_vcpu_insn_exec_cb(insn, selector0_ppc_exec_cb,
                    QEMU_PLUGIN_CB_R_REGS, (void *)(uintptr_t)pc);
    }
    if (!g_fast_bridge) return;
    for (size_t i = 0; i < n; ++i) {
        insn = qemu_plugin_tb_get_insn(tb, i);
        const uint64_t pc = qemu_plugin_insn_vaddr(insn);
        if (pc < 0x680688bcu || pc > 0x680688c4u || (pc & 3u) != 0)
            continue;
        qemu_plugin_register_vcpu_insn_exec_cb(insn, ptch_fast_bridge_exec_cb,
                                                QEMU_PLUGIN_CB_R_REGS,
                                                (void *)(uintptr_t)pc);
    }
}

static void emit_sample(const char *name, const struct sample *s, unsigned i)
{
    char b[256];
    snprintf(b, sizeof(b),
             "[QEMU-GESTALT] selector=%s sample=%u err_raw=%04x attrs=%08x "
             "entry_pc=%08x return_pc=%08x\n",
             name, i + 1, s->err, s->attrs, s->entry_pc, s->return_pc);
    qemu_plugin_outs(b);
}

static void at_exit_cb(qemu_plugin_id_t id, void *udata)
{
    (void)id; (void)udata;
    vmmap_report();
    if(g_vmcont_enabled) {
        char b[512];
        snprintf(b,sizeof(b),"[QEMU-VM-CONT] LOSSES attempts=%llu r24=%llu opcode=%llu next=%llu auth=%llu a0=%llu caller=%llu owner=%llu bytes=%llu answer=%llu sampling=arena-TB not-complete-guest-calls\n",
          (unsigned long long)g_vmcont_attempts,(unsigned long long)g_vmcont_loss[CONT_R24],
          (unsigned long long)g_vmcont_loss[CONT_OPCODE],(unsigned long long)g_vmcont_loss[CONT_NEXT],
          (unsigned long long)g_vmcont_loss[CONT_AUTH],(unsigned long long)g_vmcont_loss[CONT_A0],
          (unsigned long long)g_vmcont_loss[CONT_CALLER],(unsigned long long)g_vmcont_loss[CONT_OWNER],
          (unsigned long long)g_vmcont_loss[CONT_BYTES],(unsigned long long)g_vmcont_loss[CONT_ANSWER]);
        qemu_plugin_outs(b);ns_cont_report(&g_vmcont,qemu_plugin_outs);
    }
    if (g_vmtrail_enabled) {
        char b[512];
        snprintf(b, sizeof(b), "[QEMU-VM-TRAIL] SUMMARY arrivals=%llu unreadable=%llu steps=%llu return_inexact=%llu return_failed=%llu post_done_edges=%llu payload_base=%08x extent=%u prefix_hash=%08x\n",
                 (unsigned long long)g_vmtrail.arrivals,
                 (unsigned long long)g_vmtrail.caller_unreadable,
                 (unsigned long long)g_vmtrail_steps,
                 (unsigned long long)g_vmtrail_return_inexact,
                 (unsigned long long)g_vmtrail_return_failed,
                 (unsigned long long)g_vmsel_edges_done,
                 g_ptch.mp, g_ptch.extent, g_ptch.prefix_hash);
        qemu_plugin_outs(b);
        snprintf(b,sizeof(b),"[QEMU-VM-TRAIL] LIMITS abandoned=%llu open_at_exit=%u note=abandoned-includes-next-call-closing-retained-trail\n",(unsigned long long)g_vmtrail.abandoned,g_vmtrail.open);
        qemu_plugin_outs(b);
        for (unsigned sel = 0; sel < NS_TRAIL_SEL_SLOTS; ++sel) {
            const struct NsTrailCallers *h = &g_vmtrail.caller[sel];
            if (h->n || h->overflow) {
                snprintf(b,sizeof(b),"[QEMU-VM-TRAIL] CALLERS sel=%u distinct=%u overflow=%llu\n",sel,h->n,(unsigned long long)h->overflow);
                qemu_plugin_outs(b);
                for(unsigned k=0;k<h->n;++k) {
                    snprintf(b,sizeof(b),"[QEMU-VM-TRAIL] CALLER sel=%u raw=%08x count=%llu\n",sel,h->v[k],(unsigned long long)h->c[k]);
                    qemu_plugin_outs(b);
                }
            }
            const struct NsTrailLanding *l = &g_vmtrail.land[sel];
            if (!l->checked) continue;
            snprintf(b, sizeof(b), "[QEMU-VM-TRAIL] LANDING sel=%u checked=%llu match=%llu mismatch=%llu coordinate=raw-r24 overflow=%llu\n", sel,
                     (unsigned long long)l->checked, (unsigned long long)l->match,
                     (unsigned long long)l->mismatch, (unsigned long long)l->actual.overflow);
            qemu_plugin_outs(b);
            for (unsigned k = 0; k < l->actual.n; ++k) {
                snprintf(b, sizeof(b), "[QEMU-VM-TRAIL] LANDING-MISS sel=%u raw=%08x count=%llu\n", sel, l->actual.v[k], (unsigned long long)l->actual.c[k]);
                qemu_plugin_outs(b);
            }
        }
        for (unsigned p = 0; p < g_vmtrail.pred_n; ++p) {
            const struct NsTrailPred *pr = &g_vmtrail.pred[p];
            snprintf(b, sizeof(b), "[QEMU-VM-TRAIL] PRED sel=%u a0=%08x seen=%llu capacity=%u\n", pr->sel, pr->a0, (unsigned long long)pr->seen, NS_TRAIL_SLOTS);
            qemu_plugin_outs(b);
            for (unsigned k = 0; k < NS_TRAIL_SLOTS; ++k) {
                const struct NsTrailOcc *o = &pr->occ[k];
                if (!o->used) continue;
                snprintf(b, sizeof(b), "[QEMU-VM-TRAIL] OCC pred=%u occ=%u call=%llu sel=%u a0=%08x ans=%08x caller=%08x stub=%08x n=%u truncated=%u answer_observed=%u t_ms=%llu\n", p,k,(unsigned long long)o->call,o->sel,o->a0,o->ans,o->caller,o->stub,o->n,o->truncated,o->n > 0,(unsigned long long)o->ms);
                qemu_plugin_outs(b);
                for (unsigned j = 0; j < o->n; ++j) {
                    const uint32_t pc = o->pc[j];
                    const int owned = pc >= g_ptch.mp && (uint64_t)pc < (uint64_t)g_ptch.mp + g_ptch.extent;
                    snprintf(b, sizeof(b), "[QEMU-VM-TRAIL] PC pred=%u occ=%u index=%u raw=%08x region=%s offset=%08x\n",p,k,j,pc,owned ? "ptch-address-window" : "UNOWNED",owned ? pc-g_ptch.mp : 0);
                    qemu_plugin_outs(b);
                }
            }
        }
    }
    if (g_enabled) {
        for (unsigned i = 0; i < g_flmp_n; ++i) emit_sample("flmp", &g_flmp[i], i);
        for (unsigned i = 0; i < g_vm_n; ++i) emit_sample("vm", &g_vm[i], i);
        const int stable_flmp = g_flmp_n == SAMPLE_CAP &&
            g_flmp[0].err == g_flmp[1].err && g_flmp[0].attrs == g_flmp[1].attrs;
        const int stable_vm = g_vm_n == SAMPLE_CAP &&
            g_vm[0].err == g_vm[1].err && g_vm[0].attrs == g_vm[1].attrs;
        char b[256];
        snprintf(b, sizeof(b),
                 "[QEMU-GESTALT] summary entries=%u returns=%u flmp_samples=%u "
                 "vm_samples=%u stable=%d pending=%d read_fail=%u verdict=%s\n",
                 g_entries, g_returns, g_flmp_n, g_vm_n, stable_flmp && stable_vm,
                 g_pending.active, g_read_fail,
                 stable_flmp && stable_vm ? "PASS" : "INCONCLUSIVE");
        qemu_plugin_outs(b);
    }
    dw_emit_summary();
    sem_emit_summary();
    if (g_ptch_enabled) {
        if (g_ptch.offset_count) {
            qemu_plugin_outs("[QEMU-PTCH420] trajectory r24_offsets=");
            for (unsigned i = 0; i < g_ptch.offset_count; ++i) {
                char b[16];
                snprintf(b, sizeof(b), "%s%08x", i ? "," : "", g_ptch.offsets[i]);
                qemu_plugin_outs(b);
            }
            qemu_plugin_outs("\n");
        }
        if (g_ptch.tail_count) {
            qemu_plugin_outs("[QEMU-PTCH420] trajectory-tail r24_offsets=");
            const unsigned first = g_ptch.tail_count == PTCH_TAIL_CAP ? g_ptch.tail_next : 0;
            for (unsigned i = 0; i < g_ptch.tail_count; ++i) {
                char b[16];
                const unsigned slot = (first + i) & (PTCH_TAIL_CAP - 1u);
                snprintf(b, sizeof(b), "%s%08x*%llu", i ? "," : "",
                         g_ptch.tail_offsets[slot],
                         (unsigned long long)g_ptch.tail_repeats[slot]);
                qemu_plugin_outs(b);
            }
            qemu_plugin_outs("\n");
        }
        if (g_ptch.postinit_offset_count) {
            qemu_plugin_outs("[QEMU-PTCH420] postinit-trajectory r24_offsets=");
            for (unsigned i = 0; i < g_ptch.postinit_offset_count; ++i) {
                char b[16];
                snprintf(b, sizeof(b), "%s%08x", i ? "," : "", g_ptch.postinit_offsets[i]);
                qemu_plugin_outs(b);
            }
            qemu_plugin_outs("\n");
        }
        if (g_ptch.postinit_tail_count) {
            qemu_plugin_outs("[QEMU-PTCH420] postinit-trajectory-tail r24_offsets=");
            const unsigned first = g_ptch.postinit_tail_count == PTCH_TAIL_CAP ?
                g_ptch.postinit_tail_next : 0;
            for (unsigned i = 0; i < g_ptch.postinit_tail_count; ++i) {
                char b[32];
                const unsigned slot = (first + i) & (PTCH_TAIL_CAP - 1u);
                snprintf(b, sizeof(b), "%s%08x*%llu", i ? "," : "",
                         g_ptch.postinit_tail_offsets[slot],
                         (unsigned long long)g_ptch.postinit_tail_repeats[slot]);
                qemu_plugin_outs(b);
            }
            qemu_plugin_outs("\n");
        }
        char b[400];
        if (g_ptch.a0_byte_status != 1) {
            static const char *const why[] = {
                "not-reached", "measured", "opcode-mismatch",
                "a0-register-unavailable", "guest-vaddr-read-failed"
            };
            const unsigned status = g_ptch.a0_byte_status;
            snprintf(b, sizeof(b),
                     "[QEMU-PTCH420] A0-BYTE offset=0000132c opcode=4a10 "
                     "unavailable=%s hits=%u source=qemu-plugin-vaddr-read\n",
                     status < sizeof(why) / sizeof(why[0]) ? why[status] : "invalid-status",
                     g_ptch.a0_byte_hits);
            qemu_plugin_outs(b);
        }
        const int pass = g_ptch.state == PTCH_DONE && g_ptch.vm_results == 1 &&
            g_ptch.reject == 0 && g_ptch.read_fail == 0;
        snprintf(b, sizeof(b),
                 "[QEMU-PTCH420] summary attempts=%u getresource=%u handles=%u "
                 "jsr=%u entries=%u payload_returns=%u vm_calls=%u vm_results=%u "
                 "reject=%u read_fail=%u a0_byte=%s a0_byte_hits=%u selector0_bridge=%s "
                 "vbl_post_set=%u vbl_pre_set=%u vbl_read_fail=%u offsets=%u offset_dropped=%llu state=%u extent=%u prefix_hash=%08x verdict=%s\n",
                 g_ptch.attempts, g_ptch.getresource, g_ptch.handles, g_ptch.jsr,
                 g_ptch.entries, g_ptch.payload_returns, g_ptch.vm_calls,
                 g_ptch.vm_results, g_ptch.reject, g_ptch.read_fail,
                 g_ptch.a0_byte_status == 1 ? "PASS" : "INCONCLUSIVE",
                 g_ptch.a0_byte_hits,
                 g_selector0_bridge.stage == NS_QS0B_DONE ? "PASS" : "INCONCLUSIVE",
                 g_ptch.vbl_post_set, g_ptch.vbl_pre_set, g_ptch.vbl_read_fail, g_ptch.offset_count,
                 (unsigned long long)g_ptch.offset_dropped, g_ptch.state,
                 g_ptch.extent, g_ptch.prefix_hash, pass ? "PASS" : "INCONCLUSIVE");
        qemu_plugin_outs(b);
        snprintf(b, sizeof(b),
                 "[QEMU-PTCH420] SELECTOR0-BRIDGE summary generation=%u stage=%u "
                 "pending=%u candidates=%u arms=%u entries=%u steps=%u retires=%u rejects=%u unavailable=%u "
                 "first_reject_reason=%s reject_reason_index=%u "
                 "first_unavailable_reason=%s unavailable_reason_index=%u verdict=%s "
                 "no-forge=read-only-no-abi-claim\n",
                 g_selector0_bridge.generation, g_selector0_bridge.stage,
                 g_selector0_bridge.pending, g_selector0_bridge.candidates,
                 g_selector0_bridge.arms, g_selector0_bridge.entries,
                 g_selector0_bridge.steps, g_selector0_bridge.retires,
                 g_selector0_bridge.rejects, g_selector0_bridge.unavailable,
                 selector0_reject_name(g_selector0_bridge.reject_reason),
                 g_selector0_bridge.reject_reason_index,
                 selector0_unavailable_name(g_selector0_bridge.unavailable_reason),
                 g_selector0_bridge.unavailable_reason_index,
                 g_selector0_bridge.stage == NS_QS0B_DONE ? "PASS" : "INCONCLUSIVE");
        qemu_plugin_outs(b);
        if (g_fast_bridge) {
            snprintf(b, sizeof(b),
                     "[QEMU-PTCH420] FAST-ACTIVATION samples=%u mismatch=%u "
                     "inner-continuation=%u continuation=%08x verdict=%s "
                     "(C5-authenticated; read-only)\n",
                     g_ptch.fast_bridge_samples, g_ptch.fast_bridge_mismatch,
                     g_ptch.fast_bridge_inner_continuations,
                     g_ptch.fast_bridge_continuation,
                     g_ptch.fast_bridge_samples && !g_ptch.fast_bridge_mismatch ?
                         "PASS" : "INCONCLUSIVE");
            qemu_plugin_outs(b);
        }
        if (g_provider_loop_enabled) {
            snprintf(b, sizeof(b),
                     "[QEMU-PTCH420] PROVIDER-LOOP summary range-hits=%u hits=%u call=%u/%u rejects=%u\n",
                     g_ptch.provider_range_hits, g_ptch.provider_loop_hits,
                     g_ptch.provider_call_calls, g_ptch.provider_call_entries,
                     g_ptch.provider_loop_rejects);
            qemu_plugin_outs(b);
            snprintf(b, sizeof(b),
                     "[QEMU-VM-LIST-REGION] pc_hits=%llu r24=[%08x..%08x] "
                     "(does the oracle's PC ENTER provider+0x600..+0x800, the zero-bodied "
                     "list region New spins in? 0 => New wild-jumps into data QEMU only reads)\n",
                     (unsigned long long)g_ptch.list_region_hits,
                     g_ptch.list_region_hits ? g_ptch.list_region_lo : 0,
                     g_ptch.list_region_hits ? g_ptch.list_region_hi : 0);
            qemu_plugin_outs(b);
        }
        qemu_plugin_outs("[QEMU-PTCH420-LADDER] counts");
        for (unsigned i = 0; i < PTCH_LANDMARK_COUNT; ++i) {
            snprintf(b, sizeof(b), " %s=%u", g_ptch_landmarks[i].name,
                     g_ptch.landmark_hits[i]);
            qemu_plugin_outs(b);
        }
        qemu_plugin_outs("\n");
        qemu_plugin_outs("[QEMU-PTCH420] C5-STACK-BRIDGE counts");
        for (unsigned i = 0; i < PTCH_C5_BRIDGE_COUNT; ++i) {
            snprintf(b, sizeof(b), " %08x=%u", g_ptch_c5_bridge_pcs[i],
                     g_ptch.c5_bridge_hits[i]);
            qemu_plugin_outs(b);
        }
        qemu_plugin_outs("\n");
        snprintf(b, sizeof(b),
                 "[QEMU-PTCH420] INNER-CALL state=%u rejects=%u verdict=%s "
                 "(C5-authenticated; read-only)\n", g_ptch.inner_state,
                 g_ptch.inner_reject,
                 g_ptch.inner_state == PTCH_INNER_DONE && !g_ptch.inner_reject ?
                     "PASS" : "INCONCLUSIVE");
        qemu_plugin_outs(b);
    }
    if (g_vmsel_enabled) {
        /* 1024, not 256: the census SUMMARY below is written through this same
         * buffer and is ~530 chars once post_ptch_done_pc_edges reaches nine
         * digits.  MEASURED 2026-09-12 across four archived oracle runs (#1343,
         * #1346 and this one): every one of them was truncated mid-word at
         * `post_done_window=MEASUR`, silently dropping `verdict=CENSUS` and the
         * `note=absence-is-not-proof-of-non-issue` disclaimer -- the field a
         * reader needs most, lost exactly when the run is long enough to matter,
         * and with no newline, so the next line ran on. */
        char b[1024];
        snprintf(b, sizeof(b),
                 "[QEMU-VMSEL] static-vocabulary stubs=%u overflow=%u read_fail=%u\n",
                 g_vmsel_static_n, g_vmsel_static_overflow, g_vmsel_static_readfail);
        qemu_plugin_outs(b);
        for (unsigned i = 0; i < g_vmsel_static_n; ++i) {
            snprintf(b, sizeof(b),
                     "[QEMU-VMSEL] static selector=%u (0x%02x) anchor_rel_off=%+d\n",
                     g_vmsel_static_sel[i], g_vmsel_static_sel[i], (int)(int32_t)g_vmsel_static_off[i]);
            qemu_plugin_outs(b);
        }
        for (unsigned i = 0; i < g_vmsel_n; ++i) {
            snprintf(b, sizeof(b),
                     "[QEMU-VMSEL] issued selector=%u (0x%02x) anchor_rel_off=%+d "
                     "first_occurrence_rank=%u calls=%llu calls_after_payload_return=%llu "
                     "calls_after_ptch_done=%llu returns=%u "
                     "first_ret=%08x last_ret=%08x first_seen_after_payload_return=%u\n",
                     g_vmsel[i].selector, g_vmsel[i].selector,
                     (int)(int32_t)g_vmsel[i].stub_off, g_vmsel[i].first_seq,
                     (unsigned long long)g_vmsel[i].calls,
                     (unsigned long long)g_vmsel[i].calls_after_return,
                     (unsigned long long)g_vmsel[i].calls_after_done, g_vmsel[i].rets,
                     g_vmsel[i].first_ret, g_vmsel[i].last_ret,
                     g_vmsel[i].after_payload_return);
            qemu_plugin_outs(b);
            snprintf(b, sizeof(b),
                     "[QEMU-VMSEL] ordering selector=%u (0x%02x) anchor_rel_off=%+d "
                     "at_total_fe06_calls=%llu at_sel8=%llu at_sel3=%llu at_sel10=%llu "
                     "at_sel19=%llu at_sel2=%llu at_post_done_edges=%llu "
                     "ptch_state=%u t_ms=%llu\n",
                     g_vmsel[i].selector, g_vmsel[i].selector,
                     (int)(int32_t)g_vmsel[i].stub_off,
                     (unsigned long long)g_vmsel[i].first_at_total_calls,
                     (unsigned long long)g_vmsel[i].first_at_sel8,
                     (unsigned long long)g_vmsel[i].first_at_sel3,
                     (unsigned long long)g_vmsel[i].first_at_sel10,
                     (unsigned long long)g_vmsel[i].first_at_sel19,
                     (unsigned long long)g_vmsel[i].first_at_sel2,
                     (unsigned long long)g_vmsel[i].first_at_edges_done,
                     g_vmsel[i].first_ptch_state,
                     (unsigned long long)g_vmsel[i].first_at_ms);
            qemu_plugin_outs(b);
        }
        snprintf(b, sizeof(b),
                 "[QEMU-VMSEL] summary distinct_issued=%u static_stubs=%u overflow=%u "
                 "read_fail=%u non_moveq_fe06=%u d0_mismatch=%u unanchored=%u off_table=%u payload_authenticated=%u extent=%u prefix_hash=%08x "
                 "post_ptch_done_pc_edges=%llu post_done_window=%s "
                 "verdict=%s sampling=arena-block-head-r24 "
                 "note=absence-is-not-proof-of-non-issue\n",
                 g_vmsel_n, g_vmsel_static_n, g_vmsel_overflow, g_vmsel_read_fail,
                 g_vmsel_unshaped, g_vmsel_d0_mismatch, g_vmsel_unanchored, g_vmsel_offtable,
                 g_ptch.handles, g_ptch.extent, g_ptch.prefix_hash,
                 (unsigned long long)g_vmsel_edges_done,
                 g_vmsel_edges_done ? "MEASURED" : "VOID-UNMEASURED",
                 g_ptch.handles && g_vmsel_n ? "CENSUS" : "INCONCLUSIVE");
        qemu_plugin_outs(b);
    }
    if (g_vmret_enabled) {
        /* 1024 for the same reason the walk tables use it: a silently SHORT
         * histogram would understate the answer vocabulary, which IS the
         * verdict this line carries. */
        char b[1024];
        struct NsVmRetCensus *arms[2] = { &g_vmret_exact, &g_vmret_relaxed };
        const char *names[2] = { "EXACT", "RELAXED" };
        for (unsigned w = 0; w < 2u; ++w) {
            struct NsVmRetCensus *c = arms[w];
            ns_vm_ret_finish(c);
            snprintf(b, sizeof(b),
                     "[QEMU-VM-RET] %s PAIRING arrivals=%llu paired=%llu nested=%llu "
                     "orphan=%llu abandoned=%llu out_of_range=%llu post_done_window=%s "
                     "-- answers are 68k D0 (PPC r8) at the first sampled edge after "
                     "the trap%s. A row is a DISTRIBUTION only where paired ~= that "
                     "selector's call count; otherwise it is a SAMPLE.\n",
                     names[w], (unsigned long long)c->arrivals,
                     (unsigned long long)c->paired, (unsigned long long)c->nested,
                     (unsigned long long)c->orphan, (unsigned long long)c->abandoned,
                     (unsigned long long)c->out_of_range,
                     g_vmsel_edges_done ? "MEASURED" : "VOID-UNMEASURED",
                     w == 0 ? " WHOSE PC IS THE WORD AFTER THE TRAP (sound by "
                              "construction, but starved for `$FE06 ; rts` stubs)"
                            : " (SUSPECTED on its own: the caller may already have "
                              "clobbered D0. EXACT above is its in-band subset "
                              "control -- believe RELAXED only where the two agree)");
            qemu_plugin_outs(b);
            for (unsigned i = 0; i < (unsigned)NS_VM_RET_SLOTS; ++i) {
                const struct NsVmRetHist *h = &c->rows[i];
                if (!h->seen) continue;
                int n = snprintf(b, sizeof(b),
                         "[QEMU-VM-RET] %s sel=%u paired=%llu calls=%llu distinct=%u "
                         "overflow=%llu range=[%08x..%08x] first{ans=%08x a0=%08x} "
                         "last{ans=%08x a0=%08x}", names[w], i,
                         (unsigned long long)h->paired,
                         (unsigned long long)vmsel_calls_for(i), h->n,
                         (unsigned long long)h->overflow, h->min, h->max,
                         h->first, h->first_a0, h->last, h->last_a0);
                for (unsigned k = 0; k < h->n && n > 0 && n < (int)sizeof(b) - 24; ++k)
                    n += snprintf(b + n, sizeof(b) - (size_t)n, " %08x:%llu",
                                  h->value[k], (unsigned long long)h->count[k]);
                if (n > 0 && n < (int)sizeof(b) - 2) snprintf(b + n, sizeof(b) - (size_t)n, "\n");
                qemu_plugin_outs(b);
            }
            for (unsigned t = 0; t < c->trace_n; ++t) {
                const struct NsVmRetTrace *tr = &c->traces[t];
                snprintf(b, sizeof(b),
                         "[QEMU-VM-RET] %s sel=%u answers=%llu segments=%llu longest="
                         "%llu[ans=%08x a0=%08x..%08x]\n", names[w], tr->sel,
                         (unsigned long long)tr->answers,
                         (unsigned long long)tr->segments,
                         (unsigned long long)tr->longest.calls, tr->longest.value,
                         tr->longest.first_a0, tr->longest.last_a0);
                qemu_plugin_outs(b);
                if (!tr->answers) continue;
                for (unsigned k = 0; k < tr->head_n; ++k) {
                    const struct NsVmRetSegment *g = &tr->head[k];
                    snprintf(b, sizeof(b),
                             "[QEMU-VM-RET] %s sel=%u SEG-HEAD[%u] seq=%llu ans=%08x "
                             "a0=%08x..%08x calls=%llu ms=%llu..%llu\n", names[w],
                             tr->sel, k, (unsigned long long)g->seq, g->value,
                             g->first_a0, g->last_a0, (unsigned long long)g->calls,
                             (unsigned long long)g->first_ms,
                             (unsigned long long)g->last_ms);
                    qemu_plugin_outs(b);
                }
                for (unsigned k = 0; k < ns_vm_ret_tail_count(tr); ++k) {
                    const struct NsVmRetSegment *g = ns_vm_ret_tail_at(tr, k);
                    snprintf(b, sizeof(b),
                             "[QEMU-VM-RET] %s sel=%u SEG-TAIL[%u] seq=%llu ans=%08x "
                             "a0=%08x..%08x calls=%llu ms=%llu..%llu\n", names[w],
                             tr->sel, k, (unsigned long long)g->seq, g->value,
                             g->first_a0, g->last_a0, (unsigned long long)g->calls,
                             (unsigned long long)g->first_ms,
                             (unsigned long long)g->last_ms);
                    qemu_plugin_outs(b);
                }
            }
        }
    }
    if (g_vmwalk_enabled) {
        /* 1024: an ENDS/STARTS line carries up to NS_VM_WALK_VALUES 18-char
         * entries, and the bound test below stops cleanly rather than writing
         * past the buffer -- but a silently SHORT list would understate how many
         * distinct termini exist, which is the verdict this line carries. */
        char b[1024];
        for (unsigned k = 0; k < VMWALK_N; ++k) {
            struct NsVmWalkTrace *w = &g_vmwalk[k];
            ns_vm_walk_close(w);
            snprintf(b, sizeof(b),
                     "[QEMU-VM-WALK] sel=%u calls=%llu runs=%llu longest_run=%llu"
                     "[%08x..%08x] a0_range=[%08x..%08x] breaks{jump=%llu repeat=%llu "
                     "backstep=%llu}\n", w->sel, (unsigned long long)w->calls,
                     (unsigned long long)w->runs, (unsigned long long)w->longest.calls,
                     w->longest.start_a0, w->longest.end_a0, w->a0_min, w->a0_max,
                     (unsigned long long)w->jumps, (unsigned long long)w->repeats,
                     (unsigned long long)w->backsteps);
            qemu_plugin_outs(b);
            if (!w->calls) continue;
            int n = snprintf(b, sizeof(b), "[QEMU-VM-WALK] sel=%u ENDS n=%u overflow=%llu",
                             w->sel, w->ends.n, (unsigned long long)w->ends.overflow);
            for (unsigned i = 0; i < w->ends.n && n > 0 && (size_t)n < sizeof(b) - 24; ++i)
                n += snprintf(b + n, sizeof(b) - (size_t)n, " %08x:%llu",
                              w->ends.value[i], (unsigned long long)w->ends.count[i]);
            snprintf(b + n, sizeof(b) - (size_t)n, "\n");
            qemu_plugin_outs(b);
            n = snprintf(b, sizeof(b), "[QEMU-VM-WALK] sel=%u STARTS n=%u overflow=%llu",
                         w->sel, w->starts.n, (unsigned long long)w->starts.overflow);
            for (unsigned i = 0; i < w->starts.n && n > 0 && (size_t)n < sizeof(b) - 24; ++i)
                n += snprintf(b + n, sizeof(b) - (size_t)n, " %08x:%llu",
                              w->starts.value[i], (unsigned long long)w->starts.count[i]);
            snprintf(b + n, sizeof(b) - (size_t)n, "\n");
            qemu_plugin_outs(b);
            for (unsigned i = 0; i < w->head_n; ++i) {
                const struct NsVmWalkSegment *g = &w->head[i];
                snprintf(b, sizeof(b),
                         "[QEMU-VM-WALK] sel=%u HEAD[%2u] run=%llu a0=%08x..%08x "
                         "calls=%llu ms=%llu..%llu foreign=%llu\n", w->sel, i,
                         (unsigned long long)g->seq, g->start_a0, g->end_a0,
                         (unsigned long long)g->calls, (unsigned long long)g->first_ms,
                         (unsigned long long)g->last_ms, (unsigned long long)g->foreign);
                qemu_plugin_outs(b);
            }
            for (unsigned i = 0; i < ns_vm_walk_tail_count(w); ++i) {
                const struct NsVmWalkSegment *g = ns_vm_walk_tail_at(w, i);
                snprintf(b, sizeof(b),
                         "[QEMU-VM-WALK] sel=%u TAIL[%2u] run=%llu a0=%08x..%08x "
                         "calls=%llu ms=%llu..%llu foreign=%llu\n", w->sel, i,
                         (unsigned long long)g->seq, g->start_a0, g->end_a0,
                         (unsigned long long)g->calls, (unsigned long long)g->first_ms,
                         (unsigned long long)g->last_ms, (unsigned long long)g->foreign);
                qemu_plugin_outs(b);
            }
        }
        /* The cross-arm question in one line.  It is only readable next to the
         * census's post_done_window verdict: a selector 7 that was never
         * sampled leaves this NOT-SEEN, which is not the same as never issued. */
        snprintf(b, sizeof(b),
                 "[QEMU-VM-WALK] SEL7-VS-WALK %s sel3_calls_at_first_sel7=%llu "
                 "sel3_runs_at_first_sel7=%llu sel3_open_run_end=%08x "
                 "sel3_a0_max_at_first_sel7=%08x sel3_a0_max_final=%08x "
                 "total_fe06_at_first_sel7=%llu\n",
                 g_vmwalk_sel7_seen ? "SEEN" : "NOT-SEEN(absence is not proof of non-issue)",
                 (unsigned long long)g_vmwalk_sel7_at_sel3_calls,
                 (unsigned long long)g_vmwalk_sel7_at_sel3_runs,
                 g_vmwalk_sel7_at_sel3_end, g_vmwalk_sel7_at_sel3_max,
                 g_vmwalk[0].a0_max,
                 (unsigned long long)g_vmwalk_sel7_at_total_calls);
        qemu_plugin_outs(b);
    }
    if (g_final_selection_enabled) {
        static const char *const statuses[] = {
            "NOT-REACHED", "PENDING", "REJECT", "UNAVAILABLE", "PASS"
        };
        enum NsQfsStatus status = g_final_selection.status;
        if (status == NS_QFS_PASS && g_final_selection.discoveries != 1)
            status = NS_QFS_REJECT;
        char b[512];
        snprintf(b, sizeof(b),
            "[QEMU-FINAL-SELECTION] summary status=%s generation=%u "
            "discoveries=%u rows=%u cap=%u overflow=%u scheduler_hash=%08x "
            "rom_extent_pages=%u entry_matches=%u scheduler_matches=%u "
            "failed_page=%u relocation=content-derived "
            "mapping=current-vcpu-translation "
            "reason=%s source_path_hash=%08x source=ROM-from-disk snapshot=on "
            "semantic-fields-only=1 "
            "no-forge=read-only-translation-authenticated-guest-vaddr\n",
            statuses[status], g_final_selection.generation,
            g_final_selection.discoveries, g_final_selection.rows, NS_QFS_CAP,
            g_final_selection.overflow, g_final_selection.scheduler_hash,
            g_final_rom_plan.extent_pages, g_final_rom_plan.entry_matches,
            g_final_rom_plan.scheduler_matches, g_final_rom_failed_page,
            g_final_selection.reason ? g_final_selection.reason : "none",
            g_final_source_path_hash);
        qemu_plugin_outs(b);
    }
}

QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id,
                                           const qemu_info_t *info,
                                           int argc, char **argv)
{
    (void)info; (void)argc; (void)argv;
    const char *e = getenv("NS_QEMU_GESTALT_OBSERVER");
    g_enabled = e && *e && atoi(e) != 0;
    e = getenv("NS_QEMU_PTCH420_VM_OBSERVER");
    g_ptch_enabled = e && !strcmp(e, "1");
    e = getenv("NS_QEMU_PTCH420_PROVIDER_LOOP_RECEIPT");
    g_provider_loop_enabled = e && !strcmp(e, "1");
    e = getenv("NS_QEMU_PTCH420_FAST_ACTIVATION");
    g_fast_bridge = e && !strcmp(e, "1");
    e = getenv("NS_QEMU_VM_SELECTOR_CENSUS");
    g_vmsel_enabled = e && !strcmp(e, "1");
    /* The census derives its payload identity from the tracked ptch/420 chain;
     * it never invents its own candidate. */
    if (g_vmsel_enabled) { g_ptch_enabled = 1; g_vmsel_t0_ms = vmsel_now_ms(); }
    e = getenv("NS_QEMU_VM_WALK_TRACE");
    g_vmwalk_enabled = e && !strcmp(e, "1");
    /* UNARMABLE rather than silently off: this segments the census's arrivals
     * and shares its clock, so without the census it would print plausible
     * tables of zero runs -- the shape that has certified two wrong zeros in
     * this campaign. */
    if (g_vmwalk_enabled && !g_vmsel_enabled) {
        g_vmwalk_enabled = 0;
        qemu_plugin_outs("[QEMU-VM-WALK] UNARMABLE: needs NS_QEMU_VM_SELECTOR_CENSUS=1. "
                         "Nothing measured; this is not a walk of zero runs.\n");
    }
    if (g_vmwalk_enabled)
        for (unsigned k = 0; k < VMWALK_N; ++k)
            ns_vm_walk_init(&g_vmwalk[k], g_vmwalk_sel[k]);
    e = getenv("NS_QEMU_VM_RET_TRACE");
    g_vmret_enabled = e && !strcmp(e, "1");
    /* UNARMABLE rather than silently off, for the same reason as the walk
     * trace: without the census there are no arrivals to pair, and a table of
     * zero answers reads as "the bridge answered nothing". */
    if (g_vmret_enabled && !g_vmsel_enabled) {
        g_vmret_enabled = 0;
        qemu_plugin_outs("[QEMU-VM-RET] UNARMABLE: needs NS_QEMU_VM_SELECTOR_CENSUS=1. "
                         "Nothing measured; this is not a table of zero answers.\n");
    }
    if (g_vmret_enabled) {
        ns_vm_ret_init(&g_vmret_exact, g_vmret_sel, NS_VM_RET_TRACKERS);
        ns_vm_ret_init(&g_vmret_relaxed, g_vmret_sel, NS_VM_RET_TRACKERS);
    }
    vmcont_configure();
    vmmap_configure(info);
    e = getenv("NS_QEMU_VM_POSTRET_TRAIL");
    g_vmtrail_enabled = e && !strcmp(e, "1");
    if (g_vmtrail_enabled && !g_vmsel_enabled) {
        g_vmtrail_enabled = 0;
        qemu_plugin_outs("[QEMU-VM-TRAIL] UNARMABLE needs NS_QEMU_VM_SELECTOR_CENSUS=1; not measured\n");
    }
    if (g_vmtrail_enabled) {
        const uint32_t sels[] = {3, 3}, pages[] = {0x200fd, 0x200fc};
        ns_trail_init(&g_vmtrail, sels, pages, NULL, 2);
        g_vmtrail.depth = 4096;
        qemu_plugin_outs("[QEMU-VM-TRAIL] armed read-only raw-r24 arena-TB-edge depth=4096 predicates=3:200fd,3:200fc landing=raw-fetch-versus-stack-return no-forge=1\n");
    }
    e = getenv("NS_QEMU_STARTVM_DWELL");
    g_dwell_enabled = e && !strcmp(e, "1");
    /* The dwell oracle addresses the payload only through the tracked
     * ptch/420 chain's authenticated master pointer. */
    if (g_dwell_enabled) g_ptch_enabled = 1;
    e = getenv("NS_QEMU_PTCH420_SEMANTIC_TRAJECTORY");
    g_semantic_enabled = e && !strcmp(e, "1");
    if (g_semantic_enabled) g_ptch_enabled = 1;
    e = getenv("NS_QEMU_FINAL_SELECTION_RECEIPT");
    g_final_selection_enabled = e && !strcmp(e, "1");
    /* The final scheduler receipt derives authority only from the existing
     * selector-0 bridge.  Enabling it therefore enables that prerequisite,
     * rather than accepting an unowned scheduler lookalike. */
    if (g_final_selection_enabled) g_ptch_enabled = 1;
    if (g_final_selection_enabled) {
        const char *snapshot = getenv("NS_QEMU_RIG_SNAPSHOT_ON");
        const char *source = getenv("QEMU_DISK_IMAGE");
        if (!snapshot || strcmp(snapshot, "1") || !source || !*source)
            ns_qfs_freeze(&g_final_selection, NS_QFS_UNAVAILABLE,
                          "snapshot-source-provenance");
        else
            g_final_source_path_hash = qfs_hash_string(source);
    }
    if (!g_enabled && !g_ptch_enabled && !g_final_selection_enabled) return 0;
    if (g_ptch_enabled) ptch_parse_byte_windows();
    if (g_enabled)
        qemu_plugin_outs("[QEMU-GESTALT] armed read-only selectors=flmp,vm samples=2\n");
    if (g_ptch_enabled)
        qemu_plugin_outs("[QEMU-PTCH420] armed read-only dynamic C5/ptch420 state-machine attempts=4\n");
    if (g_dwell_enabled)
        qemu_plugin_outs("[QEMU-DWELL] armed read-only #1166 StartVM unmask-dwell "
                         "(payload-relative +7836..+78f8; no guest writes)\n");
    if (g_semantic_enabled)
        qemu_plugin_outs("[QEMU-SEMANTIC] armed read-only #1166 post-selector12 "
                         "trajectory cap=1000000 default-off\n");
    if (g_vmsel_enabled)
        qemu_plugin_outs("[QEMU-VMSEL] armed read-only $FE06 selector census (content-only)\n");
    if (g_vmwalk_enabled)
        qemu_plugin_outs("[QEMU-VM-WALK] armed read-only a0 run-length shape for selectors "
                         "3/8/10/19 (one RUN = a0 advancing by EXACTLY +1; a gap, repeat or "
                         "backstep breaks it). Scope is the census's: sampled at authenticated "
                         "stubs, so it can UNDERCOUNT and a MISSED call is indistinguishable "
                         "from a real run boundary -- read the range endpoints, not the run "
                         "count.\n");
    if (g_vmret_enabled)
        qemu_plugin_outs("[QEMU-VM-RET] armed read-only ANSWER census: 68k D0 (PPC r8) at "
                         "the first sampled 68k-PC edge after each authenticated $FE06, "
                         "paired with the selector and a0 of the call that asked. TWO arms: "
                         "EXACT (that edge is the word after the trap) and RELAXED (any next "
                         "edge). EXACT is RELAXED's in-band subset control; they are never "
                         "summed.\n");
    if (g_final_selection_enabled)
        qemu_plugin_outs("[QEMU-FINAL-SELECTION] armed read-only cap=1 "
                         "owner=selector0-generation source=ROM-from-disk snapshot=on\n");
    qemu_plugin_register_vcpu_tb_trans_cb(id, tb_trans_cb);
    qemu_plugin_register_atexit_cb(id, at_exit_cb, NULL);
    return 0;
}
