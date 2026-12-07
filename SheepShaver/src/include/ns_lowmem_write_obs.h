/*
 *  ns_lowmem_write_obs.h -- NS_LOWMEM_WRITE_OBS: writes into physical [0, end) (default end=0x00eff000)
 *  made by agents that do NOT use flat logical == physical addressing (#1959, #1621).
 *
 *  WHY (technical).  With guest VM on, the NK FlatPageList relocates every logical page in
 *  `low` by +0x4000 (logical L -> frame L+0x4000), yet interpreter DR=1 data accesses are
 *  served flat (logical L -> host L), so the running system keeps its objects at flat
 *  addresses (#1621 EFF census, i1621-census-20260923).  A writer that addresses memory
 *  PHYSICALLY or through the guest's map instead -- a PTE-routed canonical store, an MSR[DR]=0
 *  store, a bus-master DMA, a translated HLE guest buffer -- lands on the frame that flat code
 *  reads as a DIFFERENT logical page.  #1959 (dsChkErr, c2) and #1937 (CFM field) found live
 *  heap objects with 8-12 bytes of foreign data; the retained exit dumps cannot say who wrote
 *  them, because no HTAB PTE maps any `low` frame at exit and transient writers leave no trace.
 *  This observer records every such write while the run is live.
 *
 *  WHY (plain).  Two parts of the emulator disagree about where a page of memory lives.  If
 *  the part that uses the guest's map ever writes into low memory, it overwrites something
 *  the rest of the system thinks is a different page.  This counts and logs each time that
 *  happens, so a corrupted object can be matched to the write that corrupted it.
 *
 *  WHAT IT RECORDS.  Four agent classes, each hooked at the single place that class's writes
 *  converge (the call sites own the WHY for each):
 *    pte   -- canonical data-MMU RAM stores (live_write_endpoint and the composite commit
 *             loop in guest_data_mmu_live.cpp).  Every lane's CANONICAL_SLOW store ends here.
 *    dr0i  -- interpreter stores with MSR[DR]=0 (ppc_data_needs_canonical_dr1 entry).
 *    dr0j  -- ijit scalar stores with MSR[DR]=0 (ppc_jit_canonical_scalar_realm).
 *    dma   -- bus-master writes to guest RAM (ATA DBDMA and USB OHCI memory callbacks).
 *    hle   -- HLE guest buffers served VMGB_SERVED_TRANSLATED (vm_guest_buffer_host_ex).
 *             This is a pointer HANDED OUT for the caller to use, so it is a POSSIBLE write,
 *             not an observed one; the report labels it so.
 *    vmc   -- vm.hpp host-accessor writes (vm_write_memory_*, vm_memset, vm_memcpy into guest
 *             memory) whose address the paged-MMU consult (pml_live_consult_ea) REMAPPED.
 *             These accessors serve the interpreter's own flat stores and every HLE
 *             WriteMacInt, so `consulted` here counts every such write; only a remapped one
 *             can be a hit.  The #1620 EDP forge-page redirect returns before the consult and
 *             is not reported (it is our own page, not a guest mapping).
 *  A write is a HIT when its physical target starts below the configured exclusive end and, for pte/hle/vmc,
 *  its physical page differs from its logical page (an identity write is not an alias).
 *  dr0 and dma hits need no page test: their address IS physical, which is the whole point.
 *
 *  THE WITNESS (in-band, per agent).  `consulted` counts every write the hook saw at ANY
 *  address, so a zero-hit agent with consulted > 0 is a measured zero for that agent, and one
 *  with consulted == 0 prints NOT-LIVE (UNMEASURED), never a zero.  The window the #1959
 *  decision rule needs is "before the guest's first bomb", so both counters are also split
 *  at the first time DSErrCode [$0AF0] reads a value other than 0000/ffff (read at each
 *  consulted write via the reader armed with the observer).  A transient DSErrCode that
 *  returns to 0000 still latches the split: the split marks the FIRST bomb-shaped value.
 *
 *  WHAT IT DOES NOT SEE (blind_to).  Legacy-JIT inline stores; ijit/legacy stores with DR=1
 *  that stay NATMEM_DIRECT (those are the flat world itself); host HLE code that writes
 *  guest memory through ReadMacInt/WriteMacInt/Mac2HostAddr (flat by construction); the
 *  NK's own writes if they run in a lane other than the interpreter or the ijit scalar realm;
 *  PIO disk reads (the CPU copies them with ordinary flat stores); anything before arming.
 *  It does not establish that a hit CORRUPTED anything: a hit is a write to a frame whose
 *  flat owner differs, and whether it is harmful is decided offline against the exit dump.
 *
 *  COST.  Off: one load of a function pointer and a predicted-not-taken branch per hooked
 *  write (the pointer stays NULL).  On: a DSErrCode read and counter bumps per consulted
 *  write; a clock read, a per-page record and a byte bitmap update per hit.  Memory is fixed
 *  and static (~3.1 MiB BSS, capped at 16 MiB coverage, no allocation).  CPU-thread only: every hooked site runs on the
 *  emulator CPU thread (DBDMA and OHCI complete synchronously inside MMIO writes).
 */
#ifndef NS_LOWMEM_WRITE_OBS_H
#define NS_LOWMEM_WRITE_OBS_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NS_LMWO_LOW_END      0x00eff000u   /* start of the NK window; `low` is [0, this) */
#define NS_LMWO_MAX_END      0x01000000u /* bounded NK coverage; not arbitrary RAM */
#define NS_LMWO_MAX_PAGES    (NS_LMWO_MAX_END >> 12)
#define NS_LMWO_PAGES        (NS_LMWO_LOW_END >> 12)
#define NS_LMWO_PAGE_LAST    8             /* last-N records kept per page */
#define NS_LMWO_GLOBAL_RING  256           /* first-N and last-N hits kept globally */

enum {
	NS_LMWO_AGENT_PTE = 0,
	NS_LMWO_AGENT_DR0_INTERP = 1,
	NS_LMWO_AGENT_DR0_IJIT = 2,
	NS_LMWO_AGENT_DMA = 3,
	NS_LMWO_AGENT_HLE_XLATE = 4,
	NS_LMWO_AGENT_VM_CONSULT = 5,
	NS_LMWO_AGENTS = 6
};

/* The hook every site calls through.  NULL (the default) = disarmed.  Each hooked translation
 * unit DEFINES its own pointer, so unit-test binaries that link one of those files but not the
 * observer still link, and the pointer simply stays NULL there.  ns_lmwo_arm() sets them all.
 * ea: the logical address the writer meant (for dr0/dma, the physical address itself);
 * pa: the physical target; pc: the guest PC when the site has one, else 0. */
typedef void (*ns_lmwo_hook_fn)(int agent, uint32_t ea, uint32_t pa, uint32_t width, uint32_t pc);
extern ns_lmwo_hook_fn ns_lmwo_hook_gdm;   /* guest_data_mmu_live.cpp */
extern ns_lmwo_hook_fn ns_lmwo_hook_ppc;   /* ppc-execute.cpp (interpreter) */
extern ns_lmwo_hook_fn ns_lmwo_hook_jit;   /* ppc-jit.cpp (ijit scalar realm) */
extern ns_lmwo_hook_fn ns_lmwo_hook_vmgb;  /* vm_guest_buffer.cpp */
/* vm.hpp's host accessors (vm_write_memory_*, vm_memset, vm_memcpy to guest) are inline in
 * every main-binary TU, so their pointer is defined once in ppc-cpu.cpp, beside the
 * NS_VM_PAGE_CENSUS_TOUCH bitmap that uses the same arrangement. */
extern ns_lmwo_hook_fn ns_lmwo_hook_vm;

/* The HIT predicate (pure; exported for the unit test and its mutation check). */
static inline int ns_lmwo_is_hit_bounded(int agent, uint32_t ea, uint32_t pa, uint32_t end)
{
	if (pa >= end)
		return 0;
	if (agent == NS_LMWO_AGENT_PTE || agent == NS_LMWO_AGENT_HLE_XLATE ||
	    agent == NS_LMWO_AGENT_VM_CONSULT)
		return (pa >> 12) != (ea >> 12);
	return agent >= 0 && agent < NS_LMWO_AGENTS;
}

/* Retain the default predicate contract for existing callers/fixtures. */
static inline int ns_lmwo_is_hit(int agent, uint32_t ea, uint32_t pa)
{
	return ns_lmwo_is_hit_bounded(agent, ea, pa, NS_LMWO_LOW_END);
}

/* A DSErrCode value that latches the pre/post split: anything but 0000 and ffff (#1959:
 * 0000 is the idle value, ffff the boot-time initialisation). */
static inline int ns_lmwo_af0_is_bomb(uint16_t v)
{
	return v != 0x0000u && v != 0xffffu;
}

/* Reads NS_LOWMEM_WRITE_OBS once.  Unset, empty or "0": disarmed, returns 0, prints
 * "[LOWMEM-WOBS] NOT-ARMED".  "1": armed, stderr summary only.  Anything else: armed, and the
 * value is a path that receives the full per-page table at exit.  af0_reader returns guest
 * [$0AF0] (NULL = no bomb split; the report then says so).  Registers the exit report. */
/* NS_LOWMEM_WRITE_OBS_END: strict hex (optional 0x/0X), inclusive allowed range
 * [NS_LMWO_LOW_END, NS_LMWO_MAX_END]; the observed interval is [0,end). Parsed once
 * while arming, never on a write. Invalid/empty values refuse arming, no fallback.
 * Unset preserves the old output. Flat/legacy-JIT inline stores remain invisible:
 * this does not replace NS_M18_NK_WINDOW_GUARD. Reset is the test reload seam. */
int  ns_lmwo_arm_from_env(uint16_t (*af0_reader)(void));

/* The recorder (what the hook pointers point at once armed). */
void ns_lmwo_note(int agent, uint32_t ea, uint32_t pa, uint32_t width, uint32_t pc);

/* Exit report: stderr summary, and the per-page file when a path was given. */
void ns_lmwo_report(void);

/* Test seams. */
int      ns_lmwo_armed(void);
void     ns_lmwo_reset_for_test(void);
int      ns_lmwo_arm_explicit(const char *path, uint16_t (*af0_reader)(void), uint64_t (*clock_ms)(void));
uint64_t ns_lmwo_consulted(int agent, int pre_bomb_only);
uint64_t ns_lmwo_hits(int agent, int pre_bomb_only);
uint32_t ns_lmwo_page_hits(uint32_t page_index, int agent);
int      ns_lmwo_byte_written_pre_bomb(uint32_t pa);
int      ns_lmwo_bomb_latched(uint16_t *value, uint64_t *t_ms);
const char *ns_lmwo_agent_name(int agent);

#ifdef __cplusplus
}
#endif

#endif /* NS_LOWMEM_WRITE_OBS_H */
