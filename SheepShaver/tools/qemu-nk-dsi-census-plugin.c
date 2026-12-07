/*
 *  Operation NewSheep diagnostic tooling (part of the diagnostic-codex-loop).
 *  Not stock SheepShaver. Any guest/env knobs are NS_-prefixed; this plugin takes
 *  only QEMU plugin args (see below) — not env vars.
 *
 *  qemu-nk-dsi-census-plugin.c — #1170 Task-1.0-replacement, non-stopping DSI census.
 *
 *  WHY: docs/planning/newsheep/2026-09-06-1170-fault-chain-design.md §7's
 *  Task-1.0-replacement wants a real (SRR0, DSISR, DAR) observation at each of the
 *  57 admitted NanoKernel copy-family sites, on a genuine VM-on 9.2.1 QEMU-oracle
 *  boot — the SheepShaver-side force-admit instrument is structurally incapable of
 *  ever producing anything but TranslationMiss (closed 2026-09-06). Two prior
 *  attempts (docs/newworld-boot/evidence/1170-qemu-dsisr-census/manifest.json) used a
 *  GDB Remote Serial Protocol breakpoint at the DSI system handler's entry
 *  (guest-physical 0x00f132c0) plus a QEMU-monitor "info registers" round-trip
 *  (~150-200ms per hit) to read SRR0/DSISR/DAR. That stop-the-world observation is
 *  a genuine Heisenbug: it perturbs OpenBIOS's own Forth-level NVRAM-partition-
 *  recovery retry loop enough that it never converges (three independent attempts,
 *  three different stall addresses, same structural symptom; the SAME boot reaches
 *  a settled Finder desktop in ~60s with the gdbstub armed but no breakpoint set).
 *
 *  THIS PLUGIN's approach: a per-instruction exec callback attached ONLY to the TB
 *  containing the DSI system handler's entry instruction (mfspr r1,SPRG0 @
 *  guest-physical 0x00f132c0 — the corrected SS-to-QEMU-guest-phys translation is
 *  QEMU_guest_phys = SS_addr - 0x4F400000, NOT qemu-rsp-ppc.py's documented
 *  +0xafc00000 formula, which is for the raw un-shadowed firmware ROM, not this
 *  RAM-shadowed NK code — see the manifest above). The callback fires INSIDE the
 *  normal TCG execution loop, with ZERO synchronous stop of the vCPU and ZERO
 *  monitor round-trip: SRR0/DSISR/DAR are read via qemu_plugin_read_register(),
 *  the same in-process register-handle mechanism qemu-r24-plugin.c/
 *  qemu-gestalt-observer-plugin.c already use for r24/srr0/srr1 in this repo. This
 *  is the "non-stopping QEMU TCG plugin" the manifest's root_cause_found_2026-09-06
 *  entry recommends as the concrete next step.
 *
 *  REGISTER AVAILABILITY (the design doc's single biggest open technical question,
 *  now answered): a one-off register-enumeration probe against this exact QEMU
 *  11.0.2 + qemu-system-ppc mac99 target (see qemu-regdump-probe.c in this same
 *  evidence directory) confirmed the gdbstub register-descriptor list QEMU exposes
 *  to TCG plugins via qemu_plugin_get_registers() includes "dsisr", "dar", "srr0",
 *  "srr1" by name, alongside the GPRs/FPRs/VRs/other SPRs — SRR0/DSISR/DAR are
 *  fully readable through the ordinary plugin register API, no monitor round-trip
 *  needed. (Full 171-name dump is in the evidence directory's REGDUMP capture.)
 *
 *  WHAT IT LOGS: one line per DSI system-handler entry, appended to a plain text
 *  file (arg `log=/path`, default /tmp/ns-nk-dsi-census.log):
 *    [NK-DSI-CENSUS] hit=N pc=0xPPPPPPPP srr0=0xSSSSSSSS srr1=0xSSSSSSSS
 *      dsisr=0xDDDDDDDD dar=0xAAAAAAAA is_admitted_57_site=yes|no
 *      [ss_site_pc=0x... alias=ir0|ir1]
 *  `is_admitted_57_site` cross-references SRR0 (the faulting instruction's own PC,
 *  captured architecturally by hardware BEFORE this handler runs — see the design
 *  doc §2.1) against the 57-entry table transcribed from
 *  SheepShaver/src/include/ns_nk_copy_dsisr_trace.h's `ns_nk_copy_dsisr_sites[]`,
 *  under both the IR=0 (SS-addr - 0x4F400000) and IR=1 (SS-addr + 0xAFC00000
 *  by default) aliases -- see the #1983 block below; before #1983 only the
 *  IR=0 alias was keyed, which cannot see ROM code running translated.
 *
 *  Build (same recipe as qemu-r24-plugin.c/qemu-memwatch-plugin.c; macOS needs
 *  dynamic_lookup since QEMU resolves qemu_plugin_* symbols at dlopen time):
 *    cc -O2 -fPIC -shared -Wl,-undefined,dynamic_lookup \
 *       -I/opt/homebrew/include $(pkg-config --cflags glib-2.0) \
 *       SheepShaver/tools/qemu-nk-dsi-census-plugin.c $(pkg-config --libs glib-2.0) \
 *       -o /tmp/qemu-nk-dsi-census-plugin.so
 *  Load via the rig (supplies the mac99 command line + assets; NO --gdbstub, NO
 *  breakpoint — that is the entire point of this instrument):
 *    QEMU_EXTRA_ARGS="-plugin /tmp/qemu-nk-dsi-census-plugin.so,log=/tmp/census.log -d plugin" \
 *       SheepShaver/tools/qemu-rig.sh --timeout 90
 *  Output goes to BOTH the plugin log file (`log=`) and QEMU's plugin output
 *  (-d plugin -> stderr/qemu.log), so a run can be audited from either side.
 *
 *  CAVEATS:
 *   - This observes only the DSI system-handler's FIRST instruction, once per
 *     entry. It does not walk into the handler's own dispatch (that would require
 *     a broader per-instruction hook and reintroduce the kind of overhead this
 *     plugin exists to avoid). If a real hit lands, `srr0` alone is the whole
 *     fault-classification signal this design needs (§9.3's DSISR-bit switch).
 *   - Behavioral oracle only: this is the QEMU-mac99 replacement rig, a different
 *     ROM-shadow mapping than SheepShaver's own guest-physical space — the
 *     0x4F400000 translation constant applies ONLY to this rig's guest-physical
 *     addressing, not to SheepShaver's NatMem offsets.
 *   - The rig's OpenBIOS CD boot is flaky under QEMU 11.x (~2/3 of boots stall, per qemu-r24-plugin.c's own caveat) even
 *     WITHOUT any observation (see qemu-r24-plugin.c's caveat) — a run that never
 *     logs a single hit may be the rig stalling before NK code runs at all, not
 *     this plugin failing to observe; check the boot actually reached Finder
 *     (finder.png) before treating a zero-hit run as informative.
 *
 *  ---------------------------------------------------------------------------
 *  #1166 GENERALIZATION (2026-09-06): a SECOND, INDEPENDENT instrument in this
 *  same file, added for #1166 ("StartVM completion depends on host execution
 *  conditions"). #1166's `I1166-NAME-THE-INTERRUPT.md` measures a 68k-VBR
 *  vector-dispatch census (vectors 22/23/26 of `ptch` 420's own private VBR
 *  table) entirely SheepShaver-side (`ns_vector_hist.h` + `vh_record` hooked
 *  into the host interpreter/JIT's DR dispatch sites). It has NO QEMU-oracle
 *  counterpart today — the oracle's stub-22 count is derived offline by
 *  laborious r24-stream matching (`I1166-POST856-FIRST-DIVERGENCE.md`), not a
 *  live per-run instrument. This plugin's non-stopping technique generalizes
 *  directly: the same "hook one guest PC, read registers in-process" mechanism
 *  #1170 used for the PPC DSI handler entry works equally well for the 68k
 *  emulator's own dispatch loop.
 *
 *  WHY THIS PC AND NOT A PPC EXCEPTION VECTOR: #1166's v22/v23/v26 are NOT PPC
 *  hardware exception offsets (0x300/0x400/...) and NOT the NK-relocated PPC
 *  table — they are indices into a *68k* VBR table `ptch` 420 installs for
 *  itself (`I1166-NAME-THE-INTERRUPT.md` §1). The 68k CPU here is emulated
 *  by ROM code running AS ordinary PPC instructions (Apple's own 68k emulator,
 *  `LA_EmulatorCode` base 0x68060000 per `docs/newworld-boot/ADDRESS-CODEX.md`),
 *  so there is no separate 68k vCPU for QEMU to expose registers for — the only
 *  window onto "what 68k PC is executing right now" is the PPC GPR the emulator
 *  itself uses to track it. `SheepShaver/tools/qemu-rsp-ppc.py`'s own docstring
 *  names the mechanism: "r24 at DR store handlers (pc=0x6806xxxx) = live 68k PC
 *  (prefetch+2; disasm r24-2)". `docs/newworld-boot/ADDRESS-CODEX.md`'s
 *  `0x68067f64..0x68067f80` row independently names `0x68067f64` as the
 *  "hot threaded-dispatch producer" block leader that "fetches the 68k
 *  operand/next opcode ... advances r24" — i.e. the PPC PC that fires once per
 *  68k instruction dispatch, the natural non-stopping hook point for a 68k
 *  vector census. `dispatch_pc=` defaults to this address but is overridable
 *  (plugin arg, not a guessed constant) since this is emulator ROM code shared
 *  between SheepShaver and the QEMU oracle, not independently re-derived here.
 *
 *  WHY THE VECTOR TABLE IS SUPPLIED, NOT COMPUTED IN-PLUGIN: `ptch` 420's VBR
 *  table lives at a RUN-LOCAL payload base (`I1166-NAME-THE-INTERRUPT.md`'s
 *  house caveat: "the payload base is run-local, derived and cross-checked
 *  in-run from BOTH `[$1804] - 0x6a6e` and `[$0570] - 0x4ba8`") — computing it
 *  inside this plugin would need to read those 68k low-memory guest cells and
 *  translate a 68k logical address to a PPC guest-virtual one. The register-
 *  availability probe this session ran (see REGISTER AVAILABILITY note above)
 *  found the QEMU plugin API's `qemu_plugin_get_registers()` exposes NO segment
 *  registers (SR0-15) at all — confirmed by an exhaustive 171-name dump — so
 *  there is no in-plugin way to redo the MMU's own logical-to-physical/virtual
 *  step for a 68k address the way the guest's own code does it. Guessing the
 *  base (e.g. assuming identity mapping) would silently misattribute vectors on
 *  any run where that assumption is wrong. Instead: `vec=IDX:0xADDR,...` takes
 *  caller-RESOLVED, ABSOLUTE guest-virtual stub-leader addresses (the same
 *  numbers `I1166-NAME-THE-INTERRUPT.md`'s own live-table check already
 *  computes and verifies against the running guest) — this plugin only matches
 *  against them, it never derives them. This is a real, disclosed gap, not a
 *  silent approximation: with no `vec=` argument, every dispatch is logged with
 *  `"vector":null` and the caller reduces the vector identity offline.
 *
 *  WHAT IT LOGS (JSONL, one record per dispatch, to `veclog=` — default
 *  /tmp/ns-vector-census.jsonl; matches `ss-trajdiff.py`'s `--oracle-tracedb`
 *  JSONL convention per the #1166 handoff, NOT the DSI census's fixed-text
 *  line format, because a per-vector histogram / inter-arrival timing series
 *  needs raw ordered per-event records, not a pre-aggregated summary — see
 *  `I1166-REACH-COUNTS-ARE-NOT-EXECUTIONS.md` for why this corpus insists on
 *  that):
 *    {"event":"dispatch","hit":N,"dispatch_pc":"0x...","r24":"0x...",
 *     "decoded_68k_pc":"0x...","vector":IDX|null,"ticks":N|null,"ts_us":N}
 *  `ticks` is a best-effort same-instant read of the 68k low-memory `Ticks`
 *  global (`ticks_addr=`, default 0x016A) via `qemu_plugin_read_memory_vaddr()`
 *  — non-stopping, no monitor round-trip, same discipline as the register
 *  reads above. A read failure (wrong address, unmapped page) sets it to
 *  `null` rather than a fabricated 0; ADDRESS-CODEX/I1166 corpus treats a
 *  silent placeholder-vs-real-zero conflation as a standing hazard.
 *
 *  ENABLE: pass `dispatch_pc=0x...` and/or `vec=...` as plugin args; the
 *  vector-census instrumentation is entirely additive and does not touch the
 *  original DSI-census code path above (both can run in the same process,
 *  hooking two different fixed PCs, at the same non-stopping discipline).
 *
 *  NOT DONE THIS SESSION (disclosed, not papered over): no boot was run to
 *  gather actual #1166 vector-22/23/26 counts — only a bounded smoke test that
 *  the instrumentation builds, loads, and fires on `dispatch_pc`'s default.
 *  Confirming `0x68067f64` is the right PC on the QEMU-oracle rig specifically
 *  (as opposed to only in SheepShaver's own JIT/interpreter, where
 *  ADDRESS-CODEX.md's row was measured) is exactly what that smoke test
 *  verifies, but a full 68k-VBR census run against the healthy oracle is
 *  #1166's own follow-up, not attempted here.
 *  ---------------------------------------------------------------------------
 *
 *  ---------------------------------------------------------------------------
 *  #1170-VM-ON-CENSUS-CORRECTED (2026-09-07) THIRD, INDEPENDENT instrument in
 *  this file: a per-site EXECUTION-COUNT positive control, added because an
 *  independent architecture review (Fable) named a silent-miss failure mode
 *  this plugin's original design could not detect: `is_admitted_57_site`
 *  matches SRR0 -- the FAULTING instruction's own PC, captured architecturally
 *  before the DSI handler runs -- against the 57-site table, treating SRR0 as
 *  if it always equalled the site's guest-PHYSICAL address. Under VM-on, if a
 *  NanoKernel copy routine ever executes at a TRANSLATED (virtual != physical)
 *  address, every site match would silently miss and a genuine hit could read
 *  back as an uninformative "0 site hits" indistinguishable from "these sites
 *  never executed at all under VM-on". `hits>0` at the DSI handler alone is
 *  NOT a sufficient positive control against this: it only proves the handler
 *  ran, not that any of the 57 sites specifically were ever reached.
 *
 *  FIX: `site_exec_cb`, hooked onto the SAME 57 physical addresses
 *  (`g_ss_sites[i] - SS_TO_QEMU_PHYS_DELTA`) inside `tb_trans_cb`, independent
 *  of whether a fault ever occurs there -- a per-site entry counter incremented
 *  on ordinary (non-faulting) execution. This distinguishes three outcomes the
 *  DSI-hit counter alone cannot: (a) sites execute often, 0 DSIs -- real
 *  negative, VM-on paging genuinely never touches these pages during the run;
 *  (b) sites never execute at this physical address at all -- the census is
 *  measuring nothing, regardless of DSI count, and the whole result is
 *  uninformative until the address-translation risk above is resolved; (c)
 *  sites execute AND fault -- the positive result #1170 has wanted all along.
 *  Reported at atexit as a total and a per-site nonzero list, alongside the
 *  existing DSI-hit/site_hit counters -- this is purely additive, it does not
 *  change dsi_entry_cb's own logic or output format.
 *
 *  ⚠ THAT FIX WAS ITSELF BLIND (#1983). Outcome (b) above was the one every
 *  retained run reported, and it was the address risk, not a finding: the
 *  control was keyed at the SAME physical-only address as the sites, so it
 *  could not fire when they could not. The copy routine runs with MSR[IR]=1,
 *  where the oracle executes ROM at logical 0xffc00000+, so 0x500f50f4 runs at
 *  0xffcf50f4, never at the 0x00cf50f4 this file keyed.
 *  ---------------------------------------------------------------------------
 *
 *  ---------------------------------------------------------------------------
 *  #1983 (2026-09-24): TWO ALIASES AND A REAL POSITIVE CONTROL.
 *  - Sites, SRR0 and the control are matched under BOTH effective aliases,
 *    IR=0 (`SS - 0x4F400000`) and IR=1 (`SS - 0x50000000 + ir1_rom_base`,
 *    default 0xffc00000), by nk_census_match() in qemu-nk-dsi-census-match.h.
 *    Counters are kept per alias so the report shows which one fired.
 *  - Positive control: `control_ss=` (default 0x500e2544, the CFM connection
 *    worker, which the retained oracle trace shows running at 0xffce2544) is
 *    counted through the same matcher. It is a site KNOWN to execute, so if
 *    it reads 0 the keying or the ROM is wrong for this run.
 *  - Every zero is printed as UNMEASURED(reason) unless its witness fired in
 *    the same run: site_exec_total needs the control; site_hits needs the
 *    control, the DSI handler and site execution. A non-zero value is always
 *    printed, since a blind key cannot manufacture a hit.
 *  - NOT established here: that 0xffc00000 is the IR=1 base on every arm (it
 *    is overridable, and the control starves if it is wrong), or that the
 *    57-site table is right for a ROM other than 9.0.1/v02.27. No QEMU run
 *    was made with this change; its live behaviour is UNMEASURED.
 *  Offline test: SheepShaver/tools/test_qemu_nk_dsi_census_match.py
 *  (make -C SheepShaver test-tools-ci).
 *  ---------------------------------------------------------------------------
 *
 *  ---------------------------------------------------------------------------
 *  #1621 design Q2 / #1970 step 1 (2026-09-24): FAITHFUL-LANE RATES.
 *  Q2 asks what DSI, nested-DSI, ISI and PTE-insert rates the oracle takes.
 *  The #1983 census counts only first-level entries at 0x00f132c0, which
 *  cannot say whether a DSI paged anything: paging happens only on a nested
 *  DSI inside a MemRetry leaf (0x00f135a0 -> PutPTE). Added, all non-stopping:
 *  - entry counts at 0x00f13460 (first-level sibling), 0x00f135a0 (nested,
 *    one log line each, SRR0 classed vector-leaf/scalar-leaf/other) and
 *    0x00f14c20 (PutPTE);
 *  - the architectural vectors 0x300 (every DSI delivered) and 0x400 (every
 *    ISI delivered), counted only when MSR[IR]=0 so RAM code that happens to
 *    execute at logical 0x300 cannot count; 0xfff00300/400 (MSR[IP]=1) are
 *    counted separately. One log line per ISI.
 *  - per-site first-level DSI counts at the 57 sites (was only a total);
 *  - an HTAB store watch: every 4-byte store by NK code (va in
 *    [0x00f10000,0x00f40000)) whose physical address is word 0 of a PTE in the
 *    table SDR1 names. A shadow V bit per slot turns stores into inserts
 *    (V 0->1), evictions (1->0) and rewrites (1->1). SDR1 is read in the
 *    callback; a changed SDR1 resets the shadow. The shadow starts all-zero,
 *    so a slot valid before the watch first saw it counts as an insert on its
 *    first rewrite (bounded by the table's live count at that moment).
 *  - per-second series (host wall clock since install) of first-level,
 *    nested, ISI and PTE inserts.
 *  Zero rule: the NK-regime keys run at IR=0 like 0x00f132c0, so their zero is
 *  printed as a count only when 0x00f132c0 fired; the HTAB watch prints
 *  UNMEASURED unless SDR1 was readable and at least one NK store hit the HTAB.
 *  NOT established: that the NK has no PTE writer outside [0x00f10000,
 *  0x00f40000) (the count would then be a floor), or that host wall-clock
 *  seconds on TCG match guest time.
 *  ---------------------------------------------------------------------------
 */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <glib.h>
#include <qemu-plugin.h>

QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;

/* DSI system handler entry, guest-physical (QEMU mac99 rig), per the design doc's
 * verified translation: QEMU_guest_phys = SS_addr(0x503132c0) - 0x4F400000. */
#define DSI_HANDLER_ENTRY_QEMU_PHYS 0x00f132c0ULL

/* The 57-site table, the positive control, the two-alias matcher and the
 * UNMEASURED-zero verdicts live in qemu-nk-dsi-census-match.h (no QEMU/glib
 * dependency) so test_qemu_nk_dsi_census_match.py exercises this exact code
 * offline. See that header for why sites are keyed under BOTH the IR=0 and
 * IR=1 aliases (#1983). */
#include "qemu-nk-dsi-census-match.h"
#define N_SITES NK_CENSUS_N_SITES
static const uint32_t *const g_ss_sites = nk_census_sites;

/* IR=1 logical ROM base on this rig; ir1_rom_base= overrides it. */
static uint32_t g_ir1_rom_base = NK_CENSUS_QEMU_ROM_IR1_BASE;
/* Positive control (SS address); control_ss= overrides it. */
static uint32_t g_control_ss = NK_CENSUS_CONTROL_SS_DEFAULT;
static uint64_t g_control_exec[NK_ALIAS_COUNT];

static FILE *g_logfile = NULL;
static uint64_t g_hits = 0;
static uint64_t g_site_hits = 0;
static uint64_t g_site_hits_by_alias[NK_ALIAS_COUNT];

/* Positive control against the SRR0-virtual-vs-physical silent-miss risk (see
 * the #1170-VM-ON-CENSUS-CORRECTED comment block above): one counter per
 * admitted site, incremented on ORDINARY execution at that site's guest-
 * physical address, independent of fault occurrence. Indexed the same as
 * g_ss_sites[]. */
static uint64_t g_site_exec_count[N_SITES][NK_ALIAS_COUNT];
static uint64_t g_site_exec_total = 0;

/* ---- #1621 Q2 counters (see the Q2 comment block above) ---- */
#define Q2_SECS 1800
static uint64_t g_site_dsi_count[N_SITES];
static uint64_t g_q2_first_b = 0;             /* 0x00f13460 entries           */
static uint64_t g_q2_first_b_site = 0;
static uint64_t g_q2_nested = 0;              /* 0x00f135a0 entries           */
static uint64_t g_q2_nested_by_leaf[NK_LEAF_COUNT];
static uint64_t g_q2_nested_nopte = 0;        /* DSISR & 0x40000000           */
static uint64_t g_q2_putpte = 0;              /* 0x00f14c20 entries           */
static uint64_t g_q2_vec300 = 0, g_q2_vec400 = 0;          /* MSR[IR]=0 only */
static uint64_t g_q2_vec300_ip = 0, g_q2_vec400_ip = 0;    /* 0xfff00x00     */
static uint64_t g_q2_vec_ir1 = 0;
/* Split at the first NK first-level DSI entry: before it the vectors belong
 * to OpenBIOS (its own HTAB refill), after it to the NanoKernel. */
static uint64_t g_q2_vec300_post = 0, g_q2_vec400_post = 0;
static int64_t g_q2_nk_first_ms = -1;             /* 0x300/0x400 hit with IR=1    */
static uint64_t g_q2_htab_stores = 0, g_q2_pte_ins = 0, g_q2_pte_evict = 0,
                g_q2_pte_rewrite = 0, g_q2_pte_clear_idle = 0;
static uint64_t g_q2_nk_stores = 0, g_q2_sdr1_changes = 0, g_q2_sdr1_unread = 0;
static uint64_t g_q2_live_max = 0, g_q2_live = 0;
static uint32_t g_q2_sdr1 = 0, g_q2_htab_base = 0, g_q2_htab_size = 0;
static uint8_t *g_q2_shadow = NULL;           /* 1 bit per PTE slot           */
static size_t g_q2_shadow_bytes = 0;
static uint32_t g_q2_ser_first[Q2_SECS], g_q2_ser_nested[Q2_SECS],
                g_q2_ser_isi[Q2_SECS], g_q2_ser_ins[Q2_SECS];
static int64_t g_q2_t0_us = 0;
static int g_q2_max_sec = 0;
static struct qemu_plugin_register *g_msr = NULL, *g_sdr1 = NULL;

static int q2_sec(void)
{
    int64_t s = (g_get_monotonic_time() - g_q2_t0_us) / 1000000;
    if (s < 0) s = 0;
    if (s >= Q2_SECS) s = Q2_SECS - 1;
    if (s > g_q2_max_sec) g_q2_max_sec = (int)s;
    return (int)s;
}
static int64_t q2_ms(void) { return (g_get_monotonic_time() - g_q2_t0_us) / 1000; }

/* #1166 68k-VBR vector-dispatch census (see the big comment block above).
 * Independent of the DSI-census globals above: different hook PC, different
 * output file, different register (r24, not srr0/dsisr/dar). Disabled unless
 * dispatch_pc= and/or vec= is passed on the plugin command line. */
#define MAX_VEC_ENTRIES 64  /* matches ptch 420's own 64-slot VBR table */
static uint64_t g_dispatch_pc = 0x68067f64ULL; /* ADDRESS-CODEX.md hot threaded-
    dispatch producer leader; kept as the JSONL "dispatch_pc" label and as the
    single-PC hook target ONLY when dispatch_pc= is explicitly passed -- see
    NS_DR_ARENA_LO/HI below for why the DEFAULT hook condition is no longer
    this one PC (I1166-MONITOR-VS-R24-ADDRESS-SPACE.md measured a reproduced
    coverage gap: this PC never fires on a vector-handler leader even though
    execution visits the immediate neighborhood a few hundred bytes away). */
static int g_vec_enabled = 0;

/* 2026-09-06 fix (#1166, held for coordinator review). Re-reading
 * SheepShaver/src/include/ns_vector_hist.h and its call sites in
 * kpx_cpu/src/cpu/ppc/ppc-cpu.cpp (vh_record(), invoked from the JIT/
 * interpreter dispatcher's block-observer bank once per translated-block
 * boundary, UNCONDITIONALLY -- not gated on any single guest PC) shows the
 * reference SheepShaver-side instrument does not hook one fixed PPC
 * instruction at all: it samples gpr(24) at every dispatcher block boundary
 * and identifies the vector entirely by VALUE (dedup against the previous
 * r24, then a range/stride test against the live VBR stub table) -- the same
 * "which PPC PCs can carry a live 68k r24" question ppc-cpu.cpp answers with
 * its own `ns_dr_r24_live()` arena-gate helper (NS_DR_ARENA_LO/HI below,
 * copied verbatim from that function's `#define`s). `dispatch_pc=0x68067f64`
 * was a plausible reading of ADDRESS-CODEX.md's prose ("the PC that fires
 * once per 68k instruction dispatch"), but it is not what the reference
 * instrument does, and the prior #1166 session already measured that exact
 * PC's blind spot on real vector-handler leaders. Hooking every instruction
 * inside the DR arena and applying the SAME consecutive-r24 dedup as
 * VectorHist::observe() is the direct translation of the reference
 * instrument's mechanism into a QEMU TCG plugin -- not a new design.
 * `dispatch_pc=` remains available and, when explicitly passed, NARROWS the
 * hook back down to that one PC (for direct A/B comparison against this
 * arena-wide default); it never widens anything by itself. */
#define NS_DR_ARENA_LO 0x68060000ULL
#define NS_DR_ARENA_HI 0x68070000ULL
static int g_arena_wide = 1;          /* default ON: hook the whole DR arena   */
static uint32_t g_vec_prev_r24 = 0;   /* dedup state, mirrors VectorHist's own */
static int g_vec_have_prev = 0;
static uint64_t g_vec_addr[MAX_VEC_ENTRIES];
static int g_vec_idx[MAX_VEC_ENTRIES];
static int g_n_vec = 0;
static uint64_t g_vec_ticks_addr = 0x016AULL; /* 68k low-memory Ticks global */
static FILE *g_veclog = NULL;
static uint64_t g_vec_hits = 0;
static uint64_t g_vec_matched_hits = 0;
static uint64_t g_vec_per_vector_hits[MAX_VEC_ENTRIES];
static struct qemu_plugin_register *g_r24 = NULL;

/* register handles, resolved lazily (in vCPU context, per qemu-r24-plugin.c's
 * established pattern in this repo) */
static struct qemu_plugin_register *g_srr0 = NULL;
static struct qemu_plugin_register *g_srr1 = NULL;
static struct qemu_plugin_register *g_dsisr = NULL;
static struct qemu_plugin_register *g_dar = NULL;
static int g_regs_resolved = 0;
static GByteArray *g_regbuf = NULL;

static void resolve_regs(void)
{
    if (g_regs_resolved)
        return;
    g_regs_resolved = 1;
    GArray *regs = qemu_plugin_get_registers();
    if (!regs) {
        qemu_plugin_outs("[NK-DSI-CENSUS] WARNING: qemu_plugin_get_registers() "
                         "returned NULL — SRR0/DSISR/DAR will read UNAVAILABLE\n");
        return;
    }
    for (guint i = 0; i < regs->len; i++) {
        qemu_plugin_reg_descriptor *d =
            &g_array_index(regs, qemu_plugin_reg_descriptor, i);
        if (!d->name)
            continue;
        if (!strcmp(d->name, "srr0")) g_srr0 = d->handle;
        else if (!strcmp(d->name, "srr1")) g_srr1 = d->handle;
        else if (!strcmp(d->name, "dsisr")) g_dsisr = d->handle;
        else if (!strcmp(d->name, "dar")) g_dar = d->handle;
        else if (!strcmp(d->name, "r24")) g_r24 = d->handle;
        else if (!strcmp(d->name, "msr")) g_msr = d->handle;
        else if (!strcmp(d->name, "sdr1")) g_sdr1 = d->handle;
    }
    g_array_free(regs, TRUE);
    if (!g_msr || !g_sdr1) {
        char b2[160];
        snprintf(b2, sizeof(b2), "[NK-Q2] WARNING: msr=%d sdr1=%d resolved; the "
                 "vector gate / HTAB watch report UNMEASURED without them\n",
                 g_msr != NULL, g_sdr1 != NULL);
        qemu_plugin_outs(b2);
    }
    if (!g_srr0 || !g_srr1 || !g_dsisr || !g_dar) {
        char buf[256];
        snprintf(buf, sizeof(buf),
                 "[NK-DSI-CENSUS] WARNING: not all registers resolved "
                 "(srr0=%d srr1=%d dsisr=%d dar=%d) — see qemu-regdump-probe.c "
                 "output for this build's actual register name list\n",
                 g_srr0 != NULL, g_srr1 != NULL, g_dsisr != NULL, g_dar != NULL);
        qemu_plugin_outs(buf);
    }
}

static int read_reg32(struct qemu_plugin_register *h, uint32_t *out)
{
    if (!h)
        return 0;
    if (!g_regbuf)
        g_regbuf = g_byte_array_new();
    g_byte_array_set_size(g_regbuf, 0);
    if (!qemu_plugin_read_register(h, g_regbuf))
        return 0;
    guint n = g_regbuf->len;
    if (n < 4)
        return 0;
    const guint8 *p = g_regbuf->data + (n - 4);
    *out = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
    return 1;
}

/* Per-instruction exec callback, attached ONLY to the single instruction at
 * DSI_HANDLER_ENTRY_QEMU_PHYS (see tb_trans_cb below). This is the ONLY hot-path
 * cost this plugin adds — every other instruction in the boot is untouched. No
 * qemu_plugin_vcpu_pause / breakpoint / monitor round-trip is used anywhere in
 * this file: the vCPU never stops, it just runs one extra read-only callback at
 * one specific PC. This is the entire fix for the Heisenbug the gdbstub-breakpoint
 * attempts hit. */
static void dsi_entry_cb(unsigned int vcpu, void *udata)
{
    (void)vcpu;
    (void)udata;
    resolve_regs();

    uint32_t srr0 = 0, srr1 = 0, dsisr = 0, dar = 0;
    int have_srr0 = read_reg32(g_srr0, &srr0);
    int have_srr1 = read_reg32(g_srr1, &srr1);
    int have_dsisr = read_reg32(g_dsisr, &dsisr);
    int have_dar = read_reg32(g_dar, &dar);

    int entry_b = udata != NULL;   /* 0x00f13460 (Q2) vs 0x00f132c0 */
    if (g_q2_nk_first_ms < 0)
        g_q2_nk_first_ms = q2_ms();
    if (entry_b)
        g_q2_first_b++;
    else
        g_hits++;
    g_q2_ser_first[q2_sec()]++;
    /* SRR0 is the faulting instruction's EFFECTIVE address, so it carries the
     * alias the copy code ran under; match both (#1983). */
    int alias = NK_ALIAS_NONE;
    int site_idx = have_srr0
        ? nk_census_match(g_ss_sites, N_SITES, srr0, g_ir1_rom_base, &alias) : -1;
    int is_site = site_idx >= 0;
    uint32_t ss_equiv = is_site ? g_ss_sites[site_idx] : 0;
    if (is_site && entry_b) {
        g_q2_first_b_site++;
        g_site_dsi_count[site_idx]++;
    } else if (is_site) {
        g_site_hits++;
        g_site_hits_by_alias[alias]++;
        g_site_dsi_count[site_idx]++;
    }

    char buf[384];
    int k = snprintf(buf, sizeof(buf),
             "[NK-DSI-CENSUS] hit=%" PRIu64 " pc=0x%08" PRIx64
             " srr0=%s0x%08x srr1=%s0x%08x dsisr=%s0x%08x dar=%s0x%08x"
             " is_admitted_57_site=%s",
             entry_b ? g_q2_first_b : g_hits,
             entry_b ? (uint64_t)NK_Q2_FIRST_DSI_B : (uint64_t)DSI_HANDLER_ENTRY_QEMU_PHYS,
             have_srr0 ? "" : "UNAVAILABLE ", srr0,
             have_srr1 ? "" : "UNAVAILABLE ", srr1,
             have_dsisr ? "" : "UNAVAILABLE ", dsisr,
             have_dar ? "" : "UNAVAILABLE ", dar,
             is_site ? "yes" : "no");
    if (is_site)
        k += snprintf(buf + k, sizeof(buf) - k, " ss_site_pc=0x%08x alias=%s",
                      ss_equiv, nk_census_alias_name(alias));
    snprintf(buf + k, sizeof(buf) - k, " t_ms=%" PRId64 "\n", q2_ms());
    qemu_plugin_outs(buf);
    if (g_logfile) {
        fputs(buf, g_logfile);
        fflush(g_logfile);   /* small, rare event (DSI entries, not every insn) — fine to flush */
    }
}

/* Per-instruction exec callback attached to each of the 57 admitted sites'
 * guest-physical addresses (see tb_trans_cb below), independent of dsi_entry_cb
 * and of whether a fault ever occurs -- the execution-count positive control
 * described in the #1170-VM-ON-CENSUS-CORRECTED comment block above. udata
 * carries the site's index into g_ss_sites[]/g_site_exec_count[]. No register
 * reads, no logging per hit (these sites are hot low-level copy-primitive
 * code and could fire far more often than DSI entries do) -- just a counter,
 * reported once at atexit. */
/* udata packs (site index * NK_ALIAS_COUNT + alias) so the report can say
 * which alias executed. */
static void site_exec_cb(unsigned int vcpu, void *udata)
{
    (void)vcpu;
    size_t packed = (size_t)(uintptr_t)udata;
    size_t idx = packed / NK_ALIAS_COUNT, alias = packed % NK_ALIAS_COUNT;
    if (idx < N_SITES) {
        g_site_exec_count[idx][alias]++;
        g_site_exec_total++;
    }
}

/* Positive-control counter (see NK_CENSUS_CONTROL_SS_DEFAULT). udata = alias. */
static void control_exec_cb(unsigned int vcpu, void *udata)
{
    (void)vcpu;
    size_t alias = (size_t)(uintptr_t)udata;
    if (alias < NK_ALIAS_COUNT)
        g_control_exec[alias]++;
}

/* look up decoded_68k_pc against the caller-supplied vector table (exact match
 * only — a stub is several 68k words long and this lane's own methodology
 * (I1166-NAME-THE-INTERRUPT.md §1.1) rejects mid-stub words: counting them
 * would treble every service AND misattribute it to a neighbouring vector). */
static int vec_lookup(uint64_t decoded_68k_pc, int *slot_out)
{
    for (int i = 0; i < g_n_vec; i++) {
        if (g_vec_addr[i] == decoded_68k_pc) {
            *slot_out = i;
            return g_vec_idx[i];
        }
    }
    return -1;
}

/* Per-instruction exec callback for the 68k-emulator's own threaded-dispatch
 * producer (see the #1166 GENERALIZATION comment above). Fires once per 68k
 * instruction the emulator fetches — NOT once per vector entry — so a caller
 * without vec= gets a raw dispatch stream (vector:null) and reduces vector
 * identity offline; a caller with vec= gets it labelled live. Same zero-stop,
 * zero-monitor discipline as dsi_entry_cb: qemu_plugin_read_register only. */
static void vec_dispatch_cb(unsigned int vcpu, void *udata)
{
    (void)vcpu;
    const uint64_t fired_pc = (uint64_t)(uintptr_t)udata;
    resolve_regs();

    uint32_t r24 = 0;
    int have_r24 = read_reg32(g_r24, &r24);

    /* Arena-wide mode fires on EVERY instruction in [0x68060000,0x68070000),
     * so most firings observe the SAME r24 the previous firing already
     * logged (the dispatcher loop runs several PPC instructions per 68k
     * instruction). VectorHist::observe() in ns_vector_hist.h dedups on
     * exactly this condition ("one row per 68k insn") before doing anything
     * else -- reproduced verbatim here so this plugin's hit/matched counts
     * are comparable to that instrument's, not inflated by the loop body. */
    if (g_arena_wide && have_r24) {
        if (g_vec_have_prev && r24 == g_vec_prev_r24)
            return;
        g_vec_prev_r24 = r24;
        g_vec_have_prev = 1;
    }

    g_vec_hits++;

    /* qemu-rsp-ppc.py's documented convention: r24 at a DR store handler is
     * the live 68k PC, PREFETCH+2 -- the emulator has already advanced past
     * the instruction it is about to run. Subtracting 2 recovers the 68k PC
     * a vector-table cross-reference needs to match against a stub LEADER
     * address, not the address one 68k word past it. */
    uint64_t decoded_68k_pc = have_r24 ? (uint64_t)(r24 - 2) : 0;

    int slot = -1;
    int vector = have_r24 ? vec_lookup(decoded_68k_pc, &slot) : -1;
    if (vector >= 0) {
        g_vec_matched_hits++;
        if (slot >= 0 && slot < MAX_VEC_ENTRIES)
            g_vec_per_vector_hits[slot]++;
    }

    /* best-effort Ticks sample, same instant as the dispatch -- non-fatal on
     * failure (wrong address / page not yet mapped this early in boot): a
     * missing read must show up as null, never a fabricated 0 (CLAUDE.md §5,
     * the Truth Protocol's "do not forge outputs" rule applies to a silently
     * substituted placeholder value exactly as much as to a guessed one). */
    GByteArray *tbuf = g_byte_array_new();
    g_byte_array_set_size(tbuf, 2);
    int have_ticks = qemu_plugin_read_memory_vaddr(g_vec_ticks_addr, tbuf, 2);
    uint32_t ticks = have_ticks ? ((uint32_t)tbuf->data[0] << 8) | tbuf->data[1] : 0;
    g_byte_array_free(tbuf, TRUE);

    char buf[320];
    int k;
    if (have_r24) {
        k = snprintf(buf, sizeof(buf),
                 "{\"event\":\"dispatch\",\"hit\":%" PRIu64
                 ",\"dispatch_pc\":\"0x%08" PRIx64 "\",\"r24\":\"0x%08x\""
                 ",\"decoded_68k_pc\":\"0x%08" PRIx64 "\",\"vector\":%s",
                 g_vec_hits, fired_pc, r24, decoded_68k_pc,
                 vector >= 0 ? "" : "null");
        if (vector >= 0)
            k += snprintf(buf + k, sizeof(buf) - k, "%d", vector);
    } else {
        k = snprintf(buf, sizeof(buf),
                 "{\"event\":\"dispatch\",\"hit\":%" PRIu64
                 ",\"dispatch_pc\":\"0x%08" PRIx64 "\",\"r24\":null"
                 ",\"decoded_68k_pc\":null,\"vector\":null",
                 g_vec_hits, fired_pc);
    }
    if (have_ticks)
        k += snprintf(buf + k, sizeof(buf) - k, ",\"ticks\":%u", ticks);
    else
        k += snprintf(buf + k, sizeof(buf) - k, ",\"ticks\":null");
    k += snprintf(buf + k, sizeof(buf) - k, ",\"ts_us\":%" PRId64 "}\n",
                  (int64_t)g_get_monotonic_time());
    qemu_plugin_outs(buf);
    if (g_veclog) {
        fputs(buf, g_veclog);
        /* NOT flushed every line, unlike the DSI census -- dispatch fires at
         * hundreds of Hz (I1166-NAME-THE-INTERRUPT.md's 172-300/s in-window
         * rates), so an fflush() per hit here would reintroduce a real-time
         * cost this plugin exists to avoid; atexit_cb below flushes and
         * closes on shutdown. */
    }
}

/* ---- #1621 Q2 callbacks ---- */
static void q2_nested_cb(unsigned int vcpu, void *udata)
{
    (void)vcpu; (void)udata;
    resolve_regs();
    uint32_t srr0 = 0, srr1 = 0, dsisr = 0, dar = 0;
    int h0 = read_reg32(g_srr0, &srr0), h1 = read_reg32(g_srr1, &srr1);
    int h2 = read_reg32(g_dsisr, &dsisr), h3 = read_reg32(g_dar, &dar);
    g_q2_nested++;
    g_q2_ser_nested[q2_sec()]++;
    int leaf = h0 ? nk_q2_classify_leaf(srr0) : NK_LEAF_OTHER;
    g_q2_nested_by_leaf[leaf]++;
    if (h2 && (dsisr & 0x40000000u))
        g_q2_nested_nopte++;
    char buf[256];
    snprintf(buf, sizeof(buf), "[NK-NESTED-DSI] n=%" PRIu64 " srr0=%s0x%08x srr1=%s0x%08x"
             " dsisr=%s0x%08x dar=%s0x%08x leaf=%s t_ms=%" PRId64 "\n", g_q2_nested,
             h0 ? "" : "UNAVAILABLE ", srr0, h1 ? "" : "UNAVAILABLE ", srr1,
             h2 ? "" : "UNAVAILABLE ", dsisr, h3 ? "" : "UNAVAILABLE ", dar,
             nk_q2_leaf_name(leaf), q2_ms());
    if (g_logfile)
        fputs(buf, g_logfile);
}

static void q2_putpte_cb(unsigned int vcpu, void *udata)
{
    (void)vcpu; (void)udata;
    g_q2_putpte++;
}

/* udata: 0x300, 0x400, 0xfff00300 or 0xfff00400. The 0x300/0x400 keys count
 * only with MSR[IR]=0: that is how the hardware enters a vector, and it keeps
 * RAM code executing at logical 0x300 out of the count. */
static void q2_vec_cb(unsigned int vcpu, void *udata)
{
    (void)vcpu;
    uint32_t v = (uint32_t)(uintptr_t)udata;
    resolve_regs();
    uint32_t msr = 0;
    if (!read_reg32(g_msr, &msr))
        return;                      /* no gate: reported via msr=0 resolution */
    if (msr & 0x20u) {               /* MSR[IR] */
        g_q2_vec_ir1++;
        return;
    }
    int isi = 0;
    if (v == 0x300u) g_q2_vec300++;
    else if (v == 0x400u) { g_q2_vec400++; isi = 1; }
    if (g_q2_nk_first_ms >= 0) {
        if (v == 0x300u || v == 0xfff00300u) g_q2_vec300_post++;
        else g_q2_vec400_post++;
    }
    else if (v == 0xfff00300u) g_q2_vec300_ip++;
    else if (v == 0xfff00400u) { g_q2_vec400_ip++; isi = 1; }
    if (isi) {
        g_q2_ser_isi[q2_sec()]++;
        uint32_t srr0 = 0, srr1 = 0;
        int h0 = read_reg32(g_srr0, &srr0), h1 = read_reg32(g_srr1, &srr1);
        if (g_logfile)
            fprintf(g_logfile, "[NK-ISI] n=%" PRIu64 " vec=0x%08x srr0=%s0x%08x"
                    " srr1=%s0x%08x t_ms=%" PRId64 "\n", g_q2_vec400 + g_q2_vec400_ip, v,
                    h0 ? "" : "UNAVAILABLE ", srr0, h1 ? "" : "UNAVAILABLE ", srr1, q2_ms());
    }
}

static void q2_store_cb(unsigned int vcpu, qemu_plugin_meminfo_t info,
                        uint64_t vaddr, void *udata)
{
    (void)vcpu; (void)udata;
    if (!qemu_plugin_mem_is_store(info))
        return;
    g_q2_nk_stores++;
    unsigned sz = 1u << qemu_plugin_mem_size_shift(info);
    if (sz != 4)
        return;
    struct qemu_plugin_hwaddr *hw = qemu_plugin_get_hwaddr(info, vaddr);
    if (!hw || qemu_plugin_hwaddr_is_io(hw))
        return;
    uint64_t pa = qemu_plugin_hwaddr_phys_addr(hw);
    resolve_regs();
    uint32_t sdr1 = 0;
    if (!read_reg32(g_sdr1, &sdr1)) {
        g_q2_sdr1_unread++;
        return;
    }
    if (sdr1 != g_q2_sdr1) {
        g_q2_sdr1 = sdr1;
        g_q2_sdr1_changes++;
        g_q2_htab_base = g_q2_htab_size = 0;
        g_free(g_q2_shadow);
        g_q2_shadow = NULL;
        g_q2_live = 0;
        uint32_t b, z;
        if (nk_q2_htab_from_sdr1(sdr1, &b, &z)) {
            g_q2_htab_base = b;
            g_q2_htab_size = z;
            g_q2_shadow_bytes = (z / 8 + 7) / 8;
            g_q2_shadow = g_malloc0(g_q2_shadow_bytes);
        }
        if (g_logfile)
            fprintf(g_logfile, "[NK-Q2] sdr1=0x%08x htab=[0x%08x,+0x%x) t_ms=%" PRId64 "\n",
                    sdr1, g_q2_htab_base, g_q2_htab_size, q2_ms());
    }
    if (!g_q2_shadow)
        return;
    int64_t slot = nk_q2_htab_word0(pa, sz, g_q2_htab_base, g_q2_htab_size);
    if (slot < 0)
        return;
    g_q2_htab_stores++;
    qemu_plugin_mem_value mv = qemu_plugin_mem_get_value(info);
    uint32_t w0 = mv.data.u32;
    size_t byte = (size_t)slot >> 3;
    uint8_t bit = (uint8_t)(1u << (slot & 7));
    int was = (g_q2_shadow[byte] & bit) != 0, now = (w0 & 0x80000000u) != 0;
    if (!was && now) {
        g_q2_pte_ins++;
        g_q2_ser_ins[q2_sec()]++;
        g_q2_shadow[byte] |= bit;
        if (++g_q2_live > g_q2_live_max) g_q2_live_max = g_q2_live;
    } else if (was && !now) {
        g_q2_pte_evict++;
        g_q2_shadow[byte] &= (uint8_t)~bit;
        g_q2_live--;
    } else if (was && now) {
        g_q2_pte_rewrite++;
    } else {
        g_q2_pte_clear_idle++;
    }
}

/* translate callback: attach dsi_entry_cb ONLY to DSI_HANDLER_ENTRY_QEMU_PHYS.
 * The vector-census hook is now arena-wide by default (g_arena_wide, see the
 * 2026-09-06 fix comment above the globals): every instruction whose PC falls
 * in [NS_DR_ARENA_LO,NS_DR_ARENA_HI) gets vec_dispatch_cb, mirroring
 * ppc-cpu.cpp's own ns_dr_r24_live() arena gate rather than one guessed PC.
 * Passing dispatch_pc= explicitly narrows back to that single PC (arena_wide=0
 * is implied) for direct A/B comparison against this default. udata carries
 * the firing instruction's own PC so the JSONL "dispatch_pc" field records
 * where THIS hit actually fired, not a single configured constant. */
static void tb_trans_cb(qemu_plugin_id_t id, struct qemu_plugin_tb *tb)
{
    (void)id;
    size_t n = qemu_plugin_tb_n_insns(tb);
    for (size_t i = 0; i < n; i++) {
        struct qemu_plugin_insn *insn = qemu_plugin_tb_get_insn(tb, i);
        uint64_t va = qemu_plugin_insn_vaddr(insn);
        if (va == DSI_HANDLER_ENTRY_QEMU_PHYS) {
            qemu_plugin_register_vcpu_insn_exec_cb(
                insn, dsi_entry_cb, QEMU_PLUGIN_CB_R_REGS, NULL);
        }
        /* #1621 Q2 keys (NK code, IR=0, same regime as the handler above). */
        if (va == NK_Q2_FIRST_DSI_B)
            qemu_plugin_register_vcpu_insn_exec_cb(
                insn, dsi_entry_cb, QEMU_PLUGIN_CB_R_REGS, (void *)1);
        if (va == NK_Q2_NESTED_DSI)
            qemu_plugin_register_vcpu_insn_exec_cb(
                insn, q2_nested_cb, QEMU_PLUGIN_CB_R_REGS, NULL);
        if (va == NK_Q2_PUTPTE)
            qemu_plugin_register_vcpu_insn_exec_cb(
                insn, q2_putpte_cb, QEMU_PLUGIN_CB_NO_REGS, NULL);
        if (va == 0x300 || va == 0x400 || va == 0xfff00300ULL || va == 0xfff00400ULL)
            qemu_plugin_register_vcpu_insn_exec_cb(
                insn, q2_vec_cb, QEMU_PLUGIN_CB_R_REGS, (void *)(uintptr_t)va);
        if (va >= NK_Q2_NK_CODE_LO && va < NK_Q2_NK_CODE_END)
            qemu_plugin_register_vcpu_mem_cb(
                insn, q2_store_cb, QEMU_PLUGIN_CB_R_REGS, QEMU_PLUGIN_MEM_W, NULL);
        /* Per-site execution counter (independent of the branch above: a
         * TB can in principle start exactly at a site address). Keyed under
         * BOTH the IR=0 and IR=1 aliases (#1983): insn_vaddr is an effective
         * address, and the copy routine runs with translation on. O(57*2)
         * per TB translation, not per instruction executed -- tb_trans_cb
         * runs once per distinct TB. */
        int alias = NK_ALIAS_NONE;
        int s = nk_census_match(g_ss_sites, N_SITES, va, g_ir1_rom_base, &alias);
        if (s >= 0) {
            qemu_plugin_register_vcpu_insn_exec_cb(
                insn, site_exec_cb, QEMU_PLUGIN_CB_NO_REGS,
                (void *)(uintptr_t)((size_t)s * NK_ALIAS_COUNT + (size_t)alias));
        }
        /* Positive control, keyed through the same matcher and aliases. */
        if (nk_census_match(&g_control_ss, 1, va, g_ir1_rom_base, &alias) == 0) {
            qemu_plugin_register_vcpu_insn_exec_cb(
                insn, control_exec_cb, QEMU_PLUGIN_CB_NO_REGS,
                (void *)(uintptr_t)alias);
        }
        if (g_vec_enabled && g_arena_wide &&
                   va >= NS_DR_ARENA_LO && va < NS_DR_ARENA_HI) {
            qemu_plugin_register_vcpu_insn_exec_cb(
                insn, vec_dispatch_cb, QEMU_PLUGIN_CB_R_REGS,
                (void *)(uintptr_t)va);
        } else if (g_vec_enabled && !g_arena_wide && va == g_dispatch_pc) {
            qemu_plugin_register_vcpu_insn_exec_cb(
                insn, vec_dispatch_cb, QEMU_PLUGIN_CB_R_REGS,
                (void *)(uintptr_t)va);
        }
    }
}

static void atexit_cb(qemu_plugin_id_t id, void *udata)
{
    (void)id;
    (void)udata;
    /* Both census lines come from nk_census_format_report() so the printed
     * text is the tested text. A zero with no live witness in this run prints
     * UNMEASURED(reason), never 0 (#1983; docs/HOW-WE-WORK.md zero rule):
     * control-zero means the known-executing control site never fired under
     * either alias, so the aliases or the ROM are wrong for this run;
     * sites-not-executed means a 0 DSI count at the sites is not evidence they
     * would not fault. */
    struct nk_census_counts c = {
        .dsi_entries = g_hits,
        .control_exec = g_control_exec[NK_ALIAS_IR0] + g_control_exec[NK_ALIAS_IR1],
        .site_exec = g_site_exec_total,
        .site_dsi = g_site_hits,
    };
    static char rb[8192];
    nk_census_format_report(rb, sizeof(rb), &c, g_control_exec, g_site_hits_by_alias,
                            (const uint64_t (*)[NK_ALIAS_COUNT])g_site_exec_count,
                            g_ss_sites, N_SITES, g_control_ss, g_ir1_rom_base);
    qemu_plugin_outs(rb);
    if (g_logfile)
        fputs(rb, g_logfile);

    /* #1621 Q2 report. */
    {
        static char qb[16384];
        size_t ql = 0;
        char nb[64], pb[64], v3[64], v4[64], ins[64];
        nk_census_format_count(nb, sizeof(nb), g_q2_nested,
                               nk_q2_nk_unmeasured(g_q2_nested, g_hits));
        nk_census_format_count(pb, sizeof(pb), g_q2_putpte,
                               nk_q2_nk_unmeasured(g_q2_putpte, g_hits));
        nk_census_format_count(v3, sizeof(v3), g_q2_vec300, g_msr ? NULL : "msr-unreadable");
        nk_census_format_count(v4, sizeof(v4), g_q2_vec400,
                               !g_msr ? "msr-unreadable" : (g_q2_vec300 == 0 && g_q2_vec400 == 0)
                               ? "vector-hook-zero" : NULL);
        nk_census_format_count(ins, sizeof(ins), g_q2_pte_ins,
                               !g_sdr1 ? "sdr1-unreadable"
                               : g_q2_htab_stores == 0 ? "no-nk-htab-store" : NULL);
        nk_census_appendf(qb, sizeof(qb), &ql,
            "[NK-Q2] atexit: first_level_132c0=%" PRIu64 " first_level_13460=%" PRIu64
            " first_level_sites_13460=%" PRIu64 " nested_135a0=%s nested_vector_leaf=%" PRIu64
            " nested_scalar_leaf=%" PRIu64 " nested_other=%" PRIu64 " nested_dsisr_nopte=%" PRIu64
            " putpte_14c20=%s vec300_ir0=%s vec400_ir0=%s vec300_ip=%" PRIu64
            " vec400_ip=%" PRIu64 " vec_hook_ir1_skipped=%" PRIu64
            " vec300_after_nk=%" PRIu64 " vec400_after_nk=%" PRIu64 " nk_first_dsi_ms=%" PRId64 "\n",
            g_hits, g_q2_first_b, g_q2_first_b_site, nb, g_q2_nested_by_leaf[NK_LEAF_VECTOR],
            g_q2_nested_by_leaf[NK_LEAF_SCALAR], g_q2_nested_by_leaf[NK_LEAF_OTHER],
            g_q2_nested_nopte, pb, v3, v4, g_q2_vec300_ip, g_q2_vec400_ip, g_q2_vec_ir1,
            g_q2_vec300_post, g_q2_vec400_post, g_q2_nk_first_ms);
        nk_census_appendf(qb, sizeof(qb), &ql,
            "[NK-Q2] htab: sdr1=0x%08x base=0x%08x size=0x%x sdr1_changes=%" PRIu64
            " sdr1_unread=%" PRIu64 " nk_stores=%" PRIu64 " htab_word0_stores=%" PRIu64
            " pte_inserts=%s pte_evictions=%" PRIu64 " pte_rewrites=%" PRIu64
            " pte_clear_idle=%" PRIu64 " live_at_exit=%" PRIu64 " live_max=%" PRIu64 "\n",
            g_q2_sdr1, g_q2_htab_base, g_q2_htab_size, g_q2_sdr1_changes, g_q2_sdr1_unread,
            g_q2_nk_stores, g_q2_htab_stores, ins, g_q2_pte_evict, g_q2_pte_rewrite,
            g_q2_pte_clear_idle, g_q2_live, g_q2_live_max);
        nk_census_appendf(qb, sizeof(qb), &ql, "[NK-Q2] site_dsi (57 sites, both entries):");
        int anyd = 0;
        for (size_t i = 0; i < N_SITES; i++)
            if (g_site_dsi_count[i]) {
                nk_census_appendf(qb, sizeof(qb), &ql, " 0x%08" PRIx32 ":%" PRIu64,
                                  g_ss_sites[i], g_site_dsi_count[i]);
                anyd = 1;
            }
        nk_census_appendf(qb, sizeof(qb), &ql, anyd ? "\n" : " (none)\n");
        nk_census_appendf(qb, sizeof(qb), &ql,
            "[NK-Q2] series sec:first/nested/isi/pte_ins (nonzero seconds only):");
        for (int t = 0; t <= g_q2_max_sec && t < Q2_SECS; t++)
            if (g_q2_ser_first[t] || g_q2_ser_nested[t] || g_q2_ser_isi[t] || g_q2_ser_ins[t])
                nk_census_appendf(qb, sizeof(qb), &ql, " %d:%u/%u/%u/%u", t,
                                  g_q2_ser_first[t], g_q2_ser_nested[t],
                                  g_q2_ser_isi[t], g_q2_ser_ins[t]);
        nk_census_appendf(qb, sizeof(qb), &ql, "\n");
        qemu_plugin_outs(qb);
        if (g_logfile)
            fputs(qb, g_logfile);
    }

    if (g_logfile) {
        fflush(g_logfile);
        fclose(g_logfile);
        g_logfile = NULL;
    }

    if (g_vec_enabled) {
        char vb[512];
        int k = snprintf(vb, sizeof(vb),
                 "[VEC-CENSUS] atexit: dispatch_hits=%" PRIu64
                 " vector_matched=%" PRIu64 " (matched=0 with dispatch_hits>0 "
                 "and vec= supplied means no vector's stub-leader address was "
                 "ever the decoded 68k PC at a dispatch, not that dispatch "
                 "never ran) per_vector=",
                 g_vec_hits, g_vec_matched_hits);
        for (int i = 0; i < g_n_vec && k < (int)sizeof(vb) - 32; i++) {
            k += snprintf(vb + k, sizeof(vb) - k, "%d:%" PRIu64 " ",
                          g_vec_idx[i], g_vec_per_vector_hits[i]);
        }
        k += snprintf(vb + k, sizeof(vb) - k, "\n");
        qemu_plugin_outs(vb);
        if (g_veclog) {
            fputs(vb, g_veclog);
            fflush(g_veclog);
            fclose(g_veclog);
            g_veclog = NULL;
        }
    }
}

QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id,
                                           const qemu_info_t *info,
                                           int argc, char **argv)
{
    (void)info;
    const char *log_path = "/tmp/ns-nk-dsi-census.log";
    const char *veclog_path = "/tmp/ns-vector-census.jsonl";
    int have_dispatch_pc_arg = 0, have_vec_arg = 0, have_arena_wide_arg = 0;
    for (int i = 0; i < argc; i++) {
        if (strncmp(argv[i], "log=", 4) == 0) {
            log_path = argv[i] + 4;
        } else if (strncmp(argv[i], "control_ss=", 11) == 0) {
            /* SheepShaver ROM address of a site KNOWN to execute on this
             * rig; keyed through the same two aliases as the 57 sites. */
            g_control_ss = (uint32_t)strtoul(argv[i] + 11, NULL, 0);
        } else if (strncmp(argv[i], "ir1_rom_base=", 13) == 0) {
            /* Logical ROM base for the IR=1 alias (default 0xffc00000). */
            g_ir1_rom_base = (uint32_t)strtoul(argv[i] + 13, NULL, 0);
        } else if (strncmp(argv[i], "veclog=", 7) == 0) {
            veclog_path = argv[i] + 7;
        } else if (strncmp(argv[i], "dispatch_pc=", 12) == 0) {
            g_dispatch_pc = strtoull(argv[i] + 12, NULL, 0);
            have_dispatch_pc_arg = 1;
        } else if (strncmp(argv[i], "arena_wide=", 11) == 0) {
            /* Explicit override of the 2026-09-06 fix's default. 0 goes back
             * to the pre-fix single-PC behavior (dispatch_pc=, still
             * defaulting to 0x68067f64) for A/B comparison; any other value
             * forces arena-wide on even if dispatch_pc= was also passed. */
            g_arena_wide = (strtol(argv[i] + 11, NULL, 0) != 0);
            have_arena_wide_arg = 1;
        } else if (strncmp(argv[i], "ticks_addr=", 11) == 0) {
            g_vec_ticks_addr = strtoull(argv[i] + 11, NULL, 0);
        } else if (strncmp(argv[i], "vec=", 4) == 0) {
            /* vec=IDX:0xADDR,IDX:0xADDR,... -- caller-resolved ABSOLUTE
             * guest-virtual stub-leader addresses; see the #1166
             * GENERALIZATION comment above for why this plugin does not
             * derive them itself.
             *
             * CLI GOTCHA (found 2026-09-06, see docs/newworld-boot/
             * I1166-QEMU-ORACLE-VECTOR-CENSUS-RESULT.md): QEMU's own
             * `-plugin` option splits its argument list on commas BEFORE
             * this code ever runs, so `vec=22:A,23:B` truncates silently to
             * `22:A` on the actual QEMU command line. Double the commas on
             * the CLI (`vec=22:A,,23:B`) -- QEMU's parser un-escapes that
             * back to one comma per this function's own strtok_r below.
             * Always check the install banner's `n_vec=` against how many
             * vectors you intended to arm. */
            char *spec = strdup(argv[i] + 4);
            char *save = NULL;
            for (char *tok = strtok_r(spec, ",", &save); tok;
                 tok = strtok_r(NULL, ",", &save)) {
                char *colon = strchr(tok, ':');
                if (!colon || g_n_vec >= MAX_VEC_ENTRIES)
                    continue;
                *colon = '\0';
                g_vec_idx[g_n_vec] = (int)strtol(tok, NULL, 0);
                g_vec_addr[g_n_vec] = strtoull(colon + 1, NULL, 0);
                g_n_vec++;
            }
            free(spec);
            have_vec_arg = 1;
        }
    }
    g_vec_enabled = have_dispatch_pc_arg || have_vec_arg;
    /* dispatch_pc= without an explicit arena_wide= means "narrow back to that
     * one PC for comparison" (the pre-fix behavior); vec= alone (no
     * dispatch_pc=) keeps the new arena-wide default. */
    if (have_dispatch_pc_arg && !have_arena_wide_arg)
        g_arena_wide = 0;

    g_q2_t0_us = g_get_monotonic_time();
    g_logfile = fopen(log_path, "w");
    if (!g_logfile) {
        char buf[256];
        snprintf(buf, sizeof(buf),
                 "[NK-DSI-CENSUS] WARNING: cannot open log '%s' — logging to "
                 "qemu_plugin_outs only\n", log_path);
        qemu_plugin_outs(buf);
    }

    char buf[512];
    snprintf(buf, sizeof(buf),
             "[NK-DSI-CENSUS] install: handler_entry_qemu_phys=0x%08" PRIx64
             " sites=%zu aliases=ir0(ss-0x4f400000),ir1(ss-0x50000000+0x%08x)"
             " control_ss=0x%08x log=%s (non-stopping: no breakpoint, no monitor "
             "round-trip, vCPU never pauses)\n",
             (uint64_t)DSI_HANDLER_ENTRY_QEMU_PHYS, (size_t)N_SITES,
             g_ir1_rom_base, g_control_ss, log_path);
    qemu_plugin_outs(buf);
    if (g_logfile)
        fputs(buf, g_logfile);

    if (g_vec_enabled) {
        g_veclog = fopen(veclog_path, "w");
        if (!g_veclog) {
            char vwarn[256];
            snprintf(vwarn, sizeof(vwarn),
                     "[VEC-CENSUS] WARNING: cannot open veclog '%s' — "
                     "logging to qemu_plugin_outs only\n", veclog_path);
            qemu_plugin_outs(vwarn);
        }
        char hookbuf[128];
        if (g_arena_wide)
            snprintf(hookbuf, sizeof(hookbuf),
                     "arena-wide [0x%08llx,0x%08llx) (2026-09-06 fix)",
                     (unsigned long long)NS_DR_ARENA_LO,
                     (unsigned long long)NS_DR_ARENA_HI);
        else
            snprintf(hookbuf, sizeof(hookbuf),
                     "single-PC dispatch_pc=0x%08" PRIx64 " (pre-fix, "
                     "explicit dispatch_pc= given)", g_dispatch_pc);
        char vbuf[384];
        snprintf(vbuf, sizeof(vbuf),
                 "[VEC-CENSUS] install: hook=%s ticks_addr=0x%04" PRIx64
                 " n_vec=%d veclog=%s "
                 "(non-stopping: no breakpoint, no monitor round-trip, vCPU "
                 "never pauses; #1166 68k-VBR generalization)\n",
                 hookbuf, g_vec_ticks_addr, g_n_vec, veclog_path);
        qemu_plugin_outs(vbuf);
        if (g_veclog)
            fputs(vbuf, g_veclog);
    }

    qemu_plugin_register_vcpu_tb_trans_cb(id, tb_trans_cb);
    qemu_plugin_register_atexit_cb(id, atexit_cb, NULL);
    return 0;
}
