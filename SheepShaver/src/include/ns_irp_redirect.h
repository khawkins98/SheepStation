/*
 *  ns_irp_redirect.h -- WP3-K Stage 8 (#2927/#2871) 4 KiB XLATE aperture
 *  redirect for the forge InfoRecord Page [0x68ff4000, 0x68ff5000) -> live_irp.
 *
 *  WHY (technical): On NewWorld Macs, the 68k ROM reads the NanoKernel's
 *  NKHWInfo ('Hnfo') record indirectly via [0x68ffefd0] = 0x68ff4f00 (reset
 *  signature, UIT, HardwareInit/OpenPIC, level-2 IRQ PendingInts/mask, OF CI
 *  DeviceTreeBase, classic PRAM).  The guest's own PageMap maps the live IRP
 *  only at 0x5fffe000, not 0x68ff4000.  Historically, K2 (ns_m18_irp_alias)
 *  installed a 16 KiB widened mach_vm_remap of [0x68ff4000, 0x68ff8000) onto
 *  NATMEM_EMU, requiring the #2041 ns_m18_irp_collateral reroute for the three
 *  neighbouring pages [0x68ff5000, 0x68ff8000).
 *
 *  Under Coherent Memory (ns_xlate_armed != 0), every AArch64 JIT block --
 *  including 68k arena blocks -- already consults XLATE before touching
 *  NATMEM_EMU.  Redirecting just the single 4 KiB page [0x68ff4000, 0x68ff5000)
 *  to live_irp across the same three seams as ns_kdp_inforec_alias
 *  (ns_xlate_jit_data_miss, ppc_data_shadow_address, vm_do_get_real_address)
 *  gives JIT, interpreter, and host C++ one exact 4 KiB physical page with
 *  1-cycle JIT TLB fast-hits, zero HTAB-eviction DSI risk inside level-2 IRQ
 *  dispatch, zero mach_vm_remap, and zero #2041 collateral.
 *
 *  DELIBERATE LIMITS:
 *  - Opt-in default-OFF via NS_WP3=...,irp-one-page; inactive (live_irp == 0)
 *    whenever the stage is off, on Routed Memory (ns_xlate_armed == 0),
 *    OldWorld, newclassic, or before ns_m18_irp_alias validates live_irp.
 *  - Redirects only accesses wholly inside [0x68ff4000, 0x68ff5000).  Accesses
 *    straddling either page edge are rejected (falling back to the slow path
 *    in the JIT without caching a TLB entry).  width == 0 (bare pointer) maps
 *    only the start byte and does not guard later pointer arithmetic.
 *  - Reset to 0 in SheepResetNewWorldBootLatches() so same-PID Restart cleanly
 *    re-validates live_irp and re-arms on each NanoKernel generation.
 */
#ifndef NS_IRP_REDIRECT_H
#define NS_IRP_REDIRECT_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
	NS_IRP_REDIRECT_FORGE_BASE = 0x68ff4000u,
	NS_IRP_REDIRECT_PAGE_SIZE  = 0x00001000u
};

/* Active live IRP physical base (4 KiB aligned, inside guest RAM) for the
 * [0x68ff4000, 0x68ff5000) XLATE aperture redirect; 0 when inactive. */
extern uint32_t ns_irp_redirect_live_irp;

/* Direct native reader-to-backing witness counters for Stage 8 (#3401/#2927).
 * Zeroed whenever Stage 8 is off; populated only when ns_irp_redirect_live_irp
 * is armed under Coherent Memory.  Per-generation *_reported latches reset on
 * each ns_irp_redirect_note_arm() so same-PID Restart emits fresh Gen 2
 * receipts alongside cumulative per-seam counters. */
typedef struct NsIrpRedirectStats {
	uint32_t generation;
	uint32_t last_live_irp;
	uint64_t jit_fill[2];     /* [0]=read, [1]=write */
	uint64_t jit_straddle;
	uint64_t interp_hits;
	uint64_t interp_straddle;
	uint64_t host_hits;
	uint64_t host_straddle;
	uint8_t  jit_reported[2];
	uint8_t  interp_reported;
	uint8_t  host_reported;
} NsIrpRedirectStats;

extern NsIrpRedirectStats ns_irp_redirect_stats;

/* Record Stage 8 arming for a NanoKernel generation, reset per-generation
 * first-hit receipt latches, and register the exit summary once. */
void ns_irp_redirect_note_arm(uint32_t live_irp);

/* Record Stage 8 disarm across same-PID Restart. */
void ns_irp_redirect_note_reset(void);

/* Emit the Stage 8 [WP3-IRP] SUMMARY line when generation > 0; silent when
 * Stage 8 was never armed.  Returns 1 if a line was written, else 0. */
unsigned ns_irp_redirect_report(FILE *out);

static inline void ns_irp_redirect_note_jit_fill(uint32_t pc, uint32_t r24,
                                                 uint32_t ea, uint32_t pa,
                                                 uint32_t width, int store)
{
	const unsigned dir = store ? 1u : 0u;
	ns_irp_redirect_stats.jit_fill[dir]++;
	if (!ns_irp_redirect_stats.jit_reported[dir]) {
		ns_irp_redirect_stats.jit_reported[dir] = 1u;
		fprintf(stderr,
		        "[WP3-IRP] JIT-DATA-FILL gen=%u direction=%s pc=%08x r24=%08x "
		        "ea=%08x pa=%08x width=%u\n",
		        ns_irp_redirect_stats.generation, dir ? "write" : "read",
		        pc, r24, ea, pa, width);
	}
}

static inline void ns_irp_redirect_note_interp_hit(uint32_t pc, uint32_t ea,
                                                   uint32_t pa, uint32_t width)
{
	ns_irp_redirect_stats.interp_hits++;
	if (!ns_irp_redirect_stats.interp_reported) {
		ns_irp_redirect_stats.interp_reported = 1u;
		fprintf(stderr,
		        "[WP3-IRP] INTERP-DATA gen=%u pc=%08x ea=%08x pa=%08x width=%u\n",
		        ns_irp_redirect_stats.generation, pc, ea, pa, width);
	}
}

static inline void ns_irp_redirect_note_host_hit(uint32_t ea, uint32_t pa,
                                                 uint32_t width)
{
	ns_irp_redirect_stats.host_hits++;
	if (!ns_irp_redirect_stats.host_reported) {
		ns_irp_redirect_stats.host_reported = 1u;
		fprintf(stderr,
		        "[WP3-IRP] HOST-DATA gen=%u ea=%08x pa=%08x width=%u\n",
		        ns_irp_redirect_stats.generation, ea, pa, width);
	}
}

/* True iff live_irp is a valid 4 KiB-aligned physical page wholly inside
 * [ram_base, ram_base + ram_size) and distinct from 0 and the forge window. */
static inline bool ns_irp_redirect_live_pa_valid(uint32_t live_irp,
                                                 uint32_t ram_base,
                                                 uint32_t ram_size)
{
	if (live_irp == 0u || (live_irp & 0xfffu) != 0u ||
	    live_irp == NS_IRP_REDIRECT_FORGE_BASE)
		return false;
	if (ram_size < NS_IRP_REDIRECT_PAGE_SIZE || live_irp < ram_base)
		return false;
	const uint64_t live_end = (uint64_t)live_irp + (uint64_t)NS_IRP_REDIRECT_PAGE_SIZE;
	const uint64_t ram_end = (uint64_t)ram_base + (uint64_t)ram_size;
	return live_end <= ram_end;
}

/* True iff [ea, ea + width) (width > 1) crosses either the lower edge
 * (0x68ff4000) or upper edge (0x68ff5000) of the 4 KiB IRP redirect window. */
static inline bool ns_irp_redirect_crosses_edge(uint32_t ea, uint32_t width)
{
	if (width <= 1u)
		return false;
	const uint64_t start = (uint64_t)ea;
	const uint64_t end = start + (uint64_t)width;
	const uint64_t lo = (uint64_t)NS_IRP_REDIRECT_FORGE_BASE;
	const uint64_t hi = lo + (uint64_t)NS_IRP_REDIRECT_PAGE_SIZE;
	return (start < lo && end > lo) || (start >= lo && start < hi && end > hi);
}

/* Map an access [ea, ea + span) wholly inside [0x68ff4000, 0x68ff5000) to its
 * physical address in [live_irp, live_irp + 0x1000).  width == 0 maps the
 * start byte (bare pointer).  Returns false if inactive, unaligned live_irp,
 * outside the 4 KiB page, or straddling past 0x68ff5000. */
static inline bool ns_irp_redirect_map(uint32_t live_irp, uint32_t ea,
                                       uint32_t width, uint32_t *out_pa)
{
	if (live_irp == 0u || (live_irp & 0xfffu) != 0u ||
	    ea < NS_IRP_REDIRECT_FORGE_BASE)
		return false;
	const uint64_t off = (uint64_t)(ea - NS_IRP_REDIRECT_FORGE_BASE);
	const uint64_t span = width ? (uint64_t)width : 1ull;
	if (off >= NS_IRP_REDIRECT_PAGE_SIZE || off + span > NS_IRP_REDIRECT_PAGE_SIZE)
		return false;
	if (out_pa)
		*out_pa = live_irp + (uint32_t)off;
	return true;
}

#ifdef __cplusplus
}
#endif

#endif /* NS_IRP_REDIRECT_H */
