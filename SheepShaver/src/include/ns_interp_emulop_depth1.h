/*
 * ns_interp_emulop_depth1.h - Depth-1 interpreter EmulOp F-line bridge gate (#1451, #1883).
 *
 * Extracted from ppc-cpu.cpp so unit tests compile and exercise the actual gate
 * parser, kernel-checked opcode read, and admission/histogram logic directly.
 */
#ifndef NS_INTERP_EMULOP_DEPTH1_H
#define NS_INTERP_EMULOP_DEPTH1_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__APPLE__) && defined(__MACH__) && !defined(NS_BRIDGE_TEST_FORCE_NONAPPLE)
#include <mach/mach.h>
#include <mach/mach_vm.h>
#endif

#include "ns_instrument_guard.h"

extern "C" uint64_t ns_m18_natmem_emu_base;
extern uint32_t ROMBase;
#ifndef ROM_SIZE
#define ROM_SIZE 0x400000u
#endif

#ifndef NATMEM_OFFSET
#define NATMEM_OFFSET 0x400000000000UL
#endif

/* #1451 -- NS_M18_INTERP_EMULOP_DEPTH1 (default-ON since #1883; `=0` opts out).
 *
 * WHY (technical): once selector 0 publishes the VM shadow
 * (ns_m18_vm_shadow_active_flag != 0), vector_rfi_dispatch and the JIT's
 * compile-new-block seam both `goto do_interpret`, so the depth-1 main 68k
 * stream is interpreted HERE for the rest of the boot.  The EmulOp F-line
 * bridge for depth 1 only ever existed in the JIT codegen hook
 * (emit_emulop_fline_bridge, ppc-jit.cpp), and the interpreter copy below is
 * guarded `execute_depth > 1`.  The VM-shadow routing therefore silently left
 * depth 1 with NO bridge.  Measured 2026-09-13 (#1440/#1444): our own
 * rom_patches CHECK_LOAD trampoline word `fe73` at 0x502fcf08 raises a genuine
 * F-line -> frame `2000/502fcf08/002c` -> vector 11 -> DSErrCode $AF0 = 000a
 * (dsLineFErr), exactly the SysError sheepshaver_glue.cpp's bridge comment
 * predicts for an unbridged EMUL_OP.
 *
 * WHAT THIS DOES: lets the EXISTING interpreter bridge fire at
 * execute_depth == 1, and ONLY while the VM shadow is published -- or, since
 * #2336, while the JIT is disabled (NS_USE_JIT=0), when no JIT hook exists to
 * bridge depth 1 at all.  Every other predicate is unchanged, and the bridge's
 * own opcode range check (try_fline_emulop_bridge) is the ONLY admission test.
 *
 * WHY NO FAULT-PC / ADDRESS FILTER: this is PARITY with the JIT codegen hook,
 * not a widening.  SheepShaver places EMUL_OP words in RAM by design (e.g.
 * 'boot' 3 OP_FIX_BOOTSTACK `fe4c` under the "Don't modify resources in ROM"
 * guard). Refusing non-ROM fault PCs bombs the guest at ~16 s.
 *
 * DELIBERATE LIMITS: pre-publish depth-1 behaviour under JIT is byte-identical;
 * no target address is whitelisted; `=0` is a retained rollback control (#1955).
 * An unrecognised env value resolves ON (`source=default-unrecognised-env`). */
static int s_interp_emulop_depth1_state = -1;   /* -1 unresolved, 0 off, 1 on */
static const char *s_interp_emulop_depth1_source = "unresolved";

/* Pure parse of NS_M18_INTERP_EMULOP_DEPTH1 (no I/O), kept separate so the
 * offline fixture can pin every row of the default-flip table. */
static inline int ns_m18_interp_emulop_depth1_parse(const char *e, const char **source)
{
	if (!e || !*e) { *source = "default"; return 1; }
	if (strcmp(e, "1") == 0) { *source = "env"; return 1; }
	if (strcmp(e, "0") == 0) { *source = "env"; return 0; }
	*source = "default-unrecognised-env";
	return 1;
}

static ns_instrument::Measure s_interp_emulop_depth1_measure(
	"NS_M18_INTERP_EMULOP_DEPTH1",
	"depth-1 arena F-line raises BRIDGED (EmulOp/sentinel dispatched) after [NW-VM-SHADOW] or with the JIT off (#2336)",
	"depth-1 arena F-line raise-stub arrivals seen by this do_interpret site after [NW-VM-SHADOW] or with the JIT off (#2336)");
static uint64_t s_interp_emulop_depth1_refused = 0;    /* gate OFF: seen, not bridged   */
static uint64_t s_interp_emulop_depth1_refused_unreadable = 0; /* kernel copy refused: opcode UNKNOWN at ANY gate state, never dereferenced */
static uint64_t s_interp_emulop_depth1_unhandled = 0;  /* gate ON: bridge said genuine   */
static uint64_t s_interp_emulop_depth1_pre = 0;        /* depth-1 arrivals BEFORE publish (never bridged here) */
static uint64_t s_interp_emulop_nested_arrivals = 0;   /* depth>1 arrivals (pre-existing path, unchanged) */
static uint32_t s_interp_emulop_depth1_last_fault_pc = 0;
static uint16_t s_interp_emulop_depth1_last_opc = 0;

/* Q1 histogram: EVERY depth-1 post-publish arrival, admitted or refused,
 * bucketed by opcode (index = opc - 0xfe40: 0..2 sentinels, 3.. = OP_*) and by
 * fault PC.  Each PC row is labelled ROM or NOT-ROM only by the ROM-image
 * range; NOT-ROM is deliberately not a RAM claim. */
enum { NS_D1_HIST_OPC_N = 3 + 64, NS_D1_HIST_PC_N = 32 };
static uint64_t s_d1_hist_opc[NS_D1_HIST_OPC_N];
static uint64_t s_d1_hist_opc_out_of_range = 0;
static uint64_t s_d1_hist_opc_unreadable = 0;   /* fetch refused by the page probe: NOT an opcode value */
struct NsD1PcBucket { uint32_t pc; uint16_t opc; bool readable; uint64_t admitted, refused; };
static NsD1PcBucket s_d1_hist_pc[NS_D1_HIST_PC_N];
static unsigned s_d1_hist_pc_n = 0;
static uint64_t s_d1_hist_pc_overflow = 0;

static inline void ns_m18_interp_emulop_depth1_summary(void)
{
	/* Registered from powerpc_cpu::initialize(), OUTSIDE the arena lane, so a
	 * boot that never reaches a depth-1 raise still prints its verdict. */
	const char *gate = s_interp_emulop_depth1_state < 0 ? "UNRESOLVED (site never reached)"
	                   : s_interp_emulop_depth1_state ? "ON" : "OFF";
	fprintf(stderr, "[EMULOP-BRIDGE-D1] gate NS_M18_INTERP_EMULOP_DEPTH1=%s "
	        "refused_gate_off=%llu refused_unreadable=%llu unhandled=%llu "
	        "pre_publish_depth1_arrivals=%llu nested_depth>1_arrivals=%llu "
	        "last_fault_pc=%08x last_opc=%04x(ffff=UNREADABLE) admission=opcode-range-only (no fault-PC filter; ROM image [%08x,%08x) is a histogram label) "
	        "gate_source=%s\n",
	        gate, (unsigned long long)s_interp_emulop_depth1_refused,
	        (unsigned long long)s_interp_emulop_depth1_refused_unreadable,
	        (unsigned long long)s_interp_emulop_depth1_unhandled,
	        (unsigned long long)s_interp_emulop_depth1_pre,
	        (unsigned long long)s_interp_emulop_nested_arrivals,
	        (unsigned)s_interp_emulop_depth1_last_fault_pc,
	        (unsigned)s_interp_emulop_depth1_last_opc,
	        (unsigned)ROMBase, (unsigned)(ROMBase + ROM_SIZE),
	        s_interp_emulop_depth1_source);
	s_interp_emulop_depth1_measure.report(stderr, "[EMULOP-BRIDGE-D1] bridged");
	/* FAIL-LOUD (#1451 review): this counter is deliberately before the bridge's
	 * opcode-range decision, so its unit is a readable raise-stub arrival, not an
	 * EmulOp.  The histogram supplies the opcode class. */
	if (s_interp_emulop_depth1_refused || s_interp_emulop_depth1_refused_unreadable) {
		const char *state_note = s_interp_emulop_depth1_state == 1
			? "Gate was ON: readable gate-off is zero; inspect UNREADABLE separately."
			: s_interp_emulop_depth1_state == 0
			? "Gate was OFF: readable refusals are the expected control receipt; other runs need review."
			: "Gate is UNRESOLVED: no readable arrival parsed its setting; UNREADABLE has no gate verdict.";
		fprintf(stderr, "[EMULOP-BRIDGE-D1] FAIL-LOUD: %llu readable gate-off depth-1 post-publish "
		        "raise-stub arrival(s) did not invoke the bridge; %llu kernel-copy-refused arrival(s) have UNKNOWN "
		        "opcode and no F-line/vector claim. %s\n",
		        (unsigned long long)s_interp_emulop_depth1_refused,
		        (unsigned long long)s_interp_emulop_depth1_refused_unreadable, state_note);
	}
	if (!s_interp_emulop_depth1_measure.is_measurement())
		return;   /* no arrivals: the histograms below would be empty tables, not zeros */
	for (unsigned i = 0; i < NS_D1_HIST_OPC_N; ++i)
		if (s_d1_hist_opc[i])
			fprintf(stderr, "[EMULOP-BRIDGE-D1] HIST opc=%04x %s=%d arrivals=%llu\n",
			        0xfe40u + i, i < 3 ? "sentinel" : "OP_index", i < 3 ? (int)i : (int)i - 3,
			        (unsigned long long)s_d1_hist_opc[i]);
	if (s_d1_hist_opc_out_of_range)
		fprintf(stderr, "[EMULOP-BRIDGE-D1] HIST opc=OUT-OF-RANGE arrivals=%llu\n",
		        (unsigned long long)s_d1_hist_opc_out_of_range);
	if (s_d1_hist_opc_unreadable)
		fprintf(stderr, "[EMULOP-BRIDGE-D1] HIST opc=UNREADABLE arrivals=%llu "
		        "(kernel copy refused; opcode UNKNOWN, never dereferenced -- not an opcode count)\n",
		        (unsigned long long)s_d1_hist_opc_unreadable);
	for (unsigned i = 0; i < s_d1_hist_pc_n; ++i) {
		char opc_s[16];
		if (s_d1_hist_pc[i].readable) snprintf(opc_s, sizeof opc_s, "%04x", (unsigned)s_d1_hist_pc[i].opc);
		else snprintf(opc_s, sizeof opc_s, "UNREADABLE");
		fprintf(stderr, "[EMULOP-BRIDGE-D1] HIST fault_pc=%08x opc=%s %s admitted=%llu refused=%llu\n",
		        (unsigned)s_d1_hist_pc[i].pc, opc_s,
		        (s_d1_hist_pc[i].pc - ROMBase) < ROM_SIZE ? "origin=ROM" : "origin=NOT-ROM",
		        (unsigned long long)s_d1_hist_pc[i].admitted,
		        (unsigned long long)s_d1_hist_pc[i].refused);
	}
	if (s_d1_hist_pc_overflow)
		fprintf(stderr, "[EMULOP-BRIDGE-D1] HIST fault_pc=TABLE-OVERFLOW arrivals=%llu "
		        "(capacity %d distinct PCs) -- those PCs are UNNAMED, not absent\n",
		        (unsigned long long)s_d1_hist_pc_overflow, (int)NS_D1_HIST_PC_N);
}

static inline void ns_m18_interp_emulop_depth1_histogram(uint32_t fault_pc, uint16_t opc,
                                                         bool readable, bool admitted)
{
	if (!readable) s_d1_hist_opc_unreadable++;
	else {
		const unsigned oi = (unsigned)opc - 0xfe40u;
		if (oi < NS_D1_HIST_OPC_N) s_d1_hist_opc[oi]++; else s_d1_hist_opc_out_of_range++;
	}
	for (unsigned i = 0; i < s_d1_hist_pc_n; ++i)
		if (s_d1_hist_pc[i].pc == fault_pc && s_d1_hist_pc[i].readable == readable &&
		    (!readable || s_d1_hist_pc[i].opc == opc)) {
			if (admitted) s_d1_hist_pc[i].admitted++; else s_d1_hist_pc[i].refused++;
			return;
		}
	if (s_d1_hist_pc_n < NS_D1_HIST_PC_N) {
		NsD1PcBucket &b = s_d1_hist_pc[s_d1_hist_pc_n++];
		b.pc = fault_pc; b.opc = readable ? opc : 0; b.readable = readable;
		b.admitted = admitted ? 1 : 0; b.refused = admitted ? 0 : 1;
	} else
		s_d1_hist_pc_overflow++;
}

static inline bool ns_m18_interp_emulop_depth1_resolve(const char *e)
{
	if (__builtin_expect(s_interp_emulop_depth1_state < 0, false)) {
		s_interp_emulop_depth1_state =
			ns_m18_interp_emulop_depth1_parse(e, &s_interp_emulop_depth1_source);
		/* `ARMED` / `NOT-REQUESTED` stay the leading tokens so existing recipe
		 * greps keep matching; the effective value and its source follow. */
		fprintf(stderr, "[EMULOP-BRIDGE-D1] %s: NS_M18_INTERP_EMULOP_DEPTH1=%s source=%s%s "
		        "(default ON since #1883; =0 is the temporary opt-out): interpreter EmulOp bridge at execute_depth==1 "
		        "%s while the VM shadow is published; admission = EMUL_OP/sentinel opcode range only, "
		        "any fault PC (parity with the pre-publish JIT hook; pre-publish byte-identical)\n",
		        s_interp_emulop_depth1_state ? "ARMED" : "NOT-REQUESTED",
		        s_interp_emulop_depth1_state ? "ON" : "OFF",
		        s_interp_emulop_depth1_source,
		        strcmp(s_interp_emulop_depth1_source, "default-unrecognised-env") == 0
		            ? " (unrecognised value ignored; use 0 or 1)" : "",
		        s_interp_emulop_depth1_state ? "ADMITTED" : "REFUSED (counted only)");
	}
	return s_interp_emulop_depth1_state != 0;
}

/* ns_m18_guest_host_addr(): resolve a guest EA to its host address through the
 * ACTIVE base, so probes can't read the wrong page. For a low-mem EA (< 0x3000)
 * when ns_m18_natmem_emu_base is live, the 68k's private NATMEM_EMU page wins;
 * otherwise it is the identity NATMEM mapping. */
static inline uint64_t ns_m18_guest_host_addr(uint32_t ea)
{
	if (ea < 0x3000 && ns_m18_natmem_emu_base)
		return ns_m18_natmem_emu_base + ea;
	return (uint64_t)NATMEM_OFFSET + ea;
}

/* Kernel-checked 2-byte fetch for the opcode read below.  ns_m18_guest_host_addr()
 * is pure base arithmetic (never 0, never checks residency) and the NATMEM window
 * is only partially backed.  WHY mach_vm_read_overwrite and not mincore():
 * mincore() returned rc=0 for unmapped and PROT_NONE pages on Darwin 25.4;
 * mach_vm_read_overwrite() returns KERN_INVALID_ADDRESS for unmapped/PROT_NONE.
 * Non-Apple hosts refuse the fetch cleanly without dereferencing. */
static inline bool ns_m18_host_read16(uint64_t h, uint16_t *out)
{
#if defined(__APPLE__) && defined(__MACH__) && !defined(NS_BRIDGE_TEST_FORCE_NONAPPLE)
	uint8_t b[2]; mach_vm_size_t copied = 0;
	if (h == 0) return false;
	if (mach_vm_read_overwrite(mach_task_self(), (mach_vm_address_t)h, 2,
	                           (mach_vm_address_t)(uintptr_t)b, &copied) != KERN_SUCCESS || copied != 2)
		return false;
	*out = (uint16_t)(((uint16_t)b[0] << 8) | b[1]);
	return true;
#else
	(void)h; (void)out; return false;
#endif
}

template <typename EnabledFn>
static inline bool ns_m18_interp_emulop_depth1_admit_impl(int depth, uint32_t r24,
                                                          EnabledFn enabled_fn)
{
	if (depth > 1) { s_interp_emulop_nested_arrivals++; return true; }
	s_interp_emulop_depth1_measure.witnessed();
	const uint32_t fault_pc = r24 - 2;   /* r24 = faultPC+2 (lhau prefetch), same as the bridge */
	uint16_t opc = 0;
	const bool readable = ns_m18_host_read16(ns_m18_guest_host_addr(fault_pc), &opc);
	s_interp_emulop_depth1_last_fault_pc = fault_pc;
	s_interp_emulop_depth1_last_opc = readable ? opc : 0xffffu;
	/* UNREADABLE fault PC: refused regardless of gate and counted under its own
	 * class, never as opcode 0000. */
	const bool admit = readable && enabled_fn();
	if (!readable) s_interp_emulop_depth1_refused_unreadable++;
	else if (!admit) s_interp_emulop_depth1_refused++;
	ns_m18_interp_emulop_depth1_histogram(fault_pc, opc, readable, admit);
	const uint64_t n = s_interp_emulop_depth1_measure.witness_count();
	const bool rom_origin = (fault_pc - ROMBase) < ROM_SIZE;
	static uint64_t s_ram_origin_printed = 0;
	bool first_ram = false;
	if (!rom_origin && s_ram_origin_printed < 8) { s_ram_origin_printed++; first_ram = true; }
	if (n <= 8 || (n & (n - 1)) == 0 || first_ram || !readable)
		fprintf(stderr, "[EMULOP-BRIDGE-D1] arrival#%llu depth=1 fault_pc=%08x opc=%s%04x origin=%s %s%s\n",
		        (unsigned long long)n, (unsigned)fault_pc,
		        readable ? "" : "UNREADABLE/", (unsigned)(readable ? opc : 0),
		        rom_origin ? "ROM" : "NOT-ROM",
		        admit ? "ADMIT" : "REFUSE",
		        !readable ? " (kernel copy refused; opcode unknown, not dereferenced)" : admit ? "" : " (gate off)");
	return admit;
}

#endif /* NS_INTERP_EMULOP_DEPTH1_H */
