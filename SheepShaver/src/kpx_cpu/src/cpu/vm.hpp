/*
 *  vm.hpp - Virtual memory management
 *
 *  Kheperix (C) 2003-2005 Gwenole Beauchesne
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

#ifndef VM_H
#define VM_H

///
///		Optimized memory accessors
///

#if defined(__i386__) || defined(__powerpc__) || defined(__ppc__) || defined(__m68k__) || defined(__x86_64__)
# define VM_CAN_ACCESS_UNALIGNED
#endif

// Machine Layer M1 (MACHINE-LAYER-PLAN §2b, interpreter path): device-range check.
// vm.hpp is a low-level header compiled into both engines and cannot include
// mmio_bus.h, so the bus globals + slow-path entry points are forward-declared here.
// mmio_bus_active is false on the paravirtual default -> one predicted-untaken branch.
// Types use the kpx uint32/uint64 (identical underlying types to mmio_bus.cpp's
// uint32_t/uint64_t on this target, so the declarations link).
extern bool mmio_bus_active;
extern uint32 mmio_bus_lo, mmio_bus_hi;
extern uint32 mmio_sparse_lo[4], mmio_sparse_hi[4];
extern int mmio_sparse_count;
extern uint64 MMIOBusRead(uint32 addr, unsigned size);
extern void MMIOBusWrite(uint32 addr, unsigned size, uint64 value);

static inline bool vm_is_mmio(uint32 addr)
{
	if (!__builtin_expect(mmio_bus_active, 0))
		return false;
	if (addr - mmio_bus_lo < mmio_bus_hi - mmio_bus_lo)
		return true;
	const int sc = __atomic_load_n(&mmio_sparse_count, __ATOMIC_ACQUIRE);
	for (int i = 0; i < sc; i++) {
		const uint32 lo = mmio_sparse_lo[i];
		const uint32 hi = __atomic_load_n(&mmio_sparse_hi[i], __ATOMIC_ACQUIRE);
		if (addr - lo < hi - lo)
			return true;
	}
	return false;
}

#ifdef WORDS_BIGENDIAN

#ifdef VM_CAN_ACCESS_UNALIGNED

#ifndef VM_OPTIMIZED_MEMORY_ACCESS_2
#define VM_OPTIMIZED_MEMORY_ACCESS_2
static inline uint32 vm_do_read_memory_2(uint16 *a) { return *a; }
static inline void vm_do_write_memory_2(uint16 *a, uint32 v) { *a = v; }
#endif

#ifndef VM_OPTIMIZED_MEMORY_ACCESS_4
#define VM_OPTIMIZED_MEMORY_ACCESS_4
static inline uint32 vm_do_read_memory_4(uint32 *a) { return *a; }
static inline void vm_do_write_memory_4(uint32 *a, uint32 v) { *a = v; }
#endif

#ifndef VM_OPTIMIZED_MEMORY_ACCESS_8
#define VM_OPTIMIZED_MEMORY_ACCESS_8
static inline uint64 vm_do_read_memory_8(uint64 *a) { return *a; }
static inline void vm_do_write_memory_8(uint64 *a, uint64 v) { *a = v; }
#endif

#endif /* VM_CAN_ACCESS_UNALIGNED */

#else

#ifdef VM_CAN_ACCESS_UNALIGNED

#ifndef VM_OPTIMIZED_MEMORY_ACCESS_2
#define VM_OPTIMIZED_MEMORY_ACCESS_2
static inline uint32 vm_do_read_memory_2(uint16 *a) { return bswap_16(*a); }
static inline void vm_do_write_memory_2(uint16 *a, uint32 v) { *a = bswap_16(v); }
#endif

#ifndef VM_OPTIMIZED_MEMORY_ACCESS_4
#define VM_OPTIMIZED_MEMORY_ACCESS_4
static inline uint32 vm_do_read_memory_4(uint32 *a) { return bswap_32(*a); }
static inline void vm_do_write_memory_4(uint32 *a, uint32 v) { *a = bswap_32(v); }
#endif

#ifndef VM_OPTIMIZED_MEMORY_ACCESS_8
#define VM_OPTIMIZED_MEMORY_ACCESS_8
static inline uint64 vm_do_read_memory_8(uint64 *a) { return bswap_64(*a); }
static inline void vm_do_write_memory_8(uint64 *a, uint64 v) { *a = bswap_64(v); }
#endif

#endif /* VM_CAN_ACCESS_UNALIGNED */

#endif /* WORDS_BIGENDIAN */

///
///		Generic core memory accessors
///

static inline uint32 vm_do_read_memory_1(uint8 *a)
{
	return *a;
}
static inline void vm_do_write_memory_1(uint8 *a, uint32 v)
{
	*a = v;
}

#ifndef VM_OPTIMIZED_MEMORY_ACCESS_2
static inline uint32 vm_do_read_memory_2(uint16 *a)
{
	uint8 * b = (uint8 *)a;
	return (b[0] << 8) | b[1];
}
static inline void vm_do_write_memory_2(uint16 *a, uint32 v)
{
	uint8 * b = (uint8 *)a;
	b[0] = v >> 8;
	b[1] = v;
}
#endif

#ifndef VM_OPTIMIZED_MEMORY_ACCESS_4
static inline uint32 vm_do_read_memory_4(uint32 *a)
{
	uint8 * b = (uint8 *)a;
	return (b[0] << 24) | (b[1] << 16) | (b[2] << 8) | b[3];
}
static inline void vm_do_write_memory_4(uint32 *a, uint32 v)
{
	uint8 * b = (uint8 *)a;
	b[0] = v >> 24;
	b[1] = v >> 16;
	b[2] = v >> 8;
	b[3] = v;
}
#endif

#ifndef VM_OPTIMIZED_MEMORY_ACCESS_8
static inline uint64 vm_do_read_memory_8(uint64 *a)
{
	uint8 * b = (uint8 *)a;
	return
		((uint64)b[0] << 56) |
		((uint64)b[1] << 48) |
		((uint64)b[2] << 40) |
		((uint64)b[3] << 32) |
		((uint64)b[4] << 24) |
		((uint64)b[5] << 16) |
		((uint64)b[6] << 8) |
		((uint64)b[7]);
}

static inline void vm_do_write_memory_8(uint64 *a, uint64 v)
{
	uint8 * b = (uint8 *)a;
	b[0] = v >> 56;
	b[1] = v >> 48;
	b[2] = v >> 40;
	b[3] = v >> 32;
	b[4] = v >> 24;
	b[5] = v >> 16;
	b[6] = v >> 8;
	b[7] = v;
}
#endif

#ifndef VM_OPTIMIZED_MEMORY_ACCESS_2_REVERSED
static inline uint32 vm_do_read_memory_2_reversed(uint16 *a)
{
	uint8 * b = (uint8 *)a;
	return b[0] | (b[1] << 8);
}
static inline void vm_do_write_memory_2_reversed(uint16 *a, uint32 v)
{
	uint8 * b = (uint8 *)a;
	b[0] = v;
	b[1] = v >> 8;
}
#endif

#ifndef VM_OPTIMIZED_MEMORY_ACCESS_4_REVERSED
static inline uint32 vm_do_read_memory_4_reversed(uint32 *a)
{
	uint8 * b = (uint8 *)a;
	return b[0] | (b[1] << 8) | (b[2] << 16) | (b[3] << 24);
}
static inline void vm_do_write_memory_4_reversed(uint32 *a, uint32 v)
{
	uint8 * b = (uint8 *)a;
	b[0] = v;
	b[1] = v >> 8;
	b[2] = v >> 16;
	b[3] = v >> 24;
}
#endif

///
///		Actual memory accessors visible to CPU through virtual addresses
///

typedef uintptr vm_addr_t;

#if REAL_ADDRESSING
const uintptr VMBaseDiff = 0;
#elif DIRECT_ADDRESSING
#ifdef MEM_BULK
extern uintptr VMBaseDiff;
#elif defined(NATMEM_OFFSET)
const uintptr VMBaseDiff = NATMEM_OFFSET;
#endif
// Wrap address to 32-bit if we are not using 33-bit addressing space
#if defined(SHEEPSHAVER) && SIZEOF_VOID_P == 8
#define vm_wrap_address(ADDR) (uintptr)(uint32)(ADDR)
#endif
#endif
#ifndef vm_wrap_address
#define vm_wrap_address(ADDR) (ADDR)
#endif

#if REAL_ADDRESSING || DIRECT_ADDRESSING
#ifdef SHEEPSHAVER
/* S1 T4a: live paged-MMU per-access consult. Declared here (not via a heavy include)
 * to keep vm.hpp's dependency surface minimal; both defined in the binary (gate mirror
 * in ppc-cpu.cpp, consult in machine/paged_mmu_live.cpp), and vm.hpp is only included
 * by main-binary TUs (no standalone test pulls it), so this is link-safe.
 * ★B8: read the gate MIRROR GLOBAL directly (a plain load) — NOT PagedMmuEnabled(),
 * which would be a per-access function call. Default false; set only on the gated path. */
extern bool g_paged_mmu_active;
extern "C" uint32_t pml_live_consult_ea(uint32_t ea);
extern "C" int pml_live_data_translation_on(void);
/* #1151 NS_VM_PAGE_CENSUS_TOUCH bitmap; armed in ppc-cpu.cpp ns_vm_census_touch_arm().
 * One bit per 4K page over the WHOLE 32-bit guest page space (base 0, 2^20 pages,
 * 128 KiB) -- deliberately NOT the RAMSize>>12 shape the original arm used, which
 * silently made 99.2% of the rows it claimed to cover ineligible (the motivating
 * failure recorded in ns_instrument_guard.h "Coverage"). NULL unless armed. */
extern "C" unsigned char *ns_vm_touch_bitmap;
extern "C" uint32_t ns_vm_touch_pages;
extern "C" uint32_t ns_vm_touch_base;
extern "C" unsigned long long ns_vm_touch_marks;
/* #1620 T1a (NS_M18_EDP_REDIRECT, default off): forge EmulatorData page redirect
 * (W-D seam). The KernelData page (T1b) is not in this tree; see diag/1639-t1b-fix. */
#include "edp_redirect.h"
#include "ns_kdp_inforec_alias.h"
#include "ns_irp_redirect.h"
#include "ns_lowmem_write_obs.h"   /* #1959: aliased low-memory write observer hook */
/* Same declaration as vm_shadow_map.h; used only to split W-D redirect counts pre/post publish. */
extern "C" volatile uint32_t ns_m18_vm_shadow_active_flag;
#if !defined(PPC_JIT_STANDALONE_HARNESS)
/* #1621 S0 HLE lane (NS_M18_FLATMAP_CENSUS_LANES=hle, default off): nonzero only
 * inside an armed EmulOp/native-op handler (ppc-execute.cpp ns_fl_hle_scope_enter). */
extern "C" volatile uint32_t ns_fl_hle_scope;
extern "C" void ns_fl_hle_note(uint32_t addr, uint32_t width);
/* #1621 S1a (NS_M18_BLUE_VIEW=low, default off): nonzero once the low-memory
 * alias is built; written once before any guest code (ppc-execute.cpp). */
extern "C" volatile uint32_t ns_s1_low_armed;
extern "C" uint64 ns_m18_natmem_emu_base;
/* #1621 S3 PR1 (NS_M18_XLATE=1, default off; ppc-execute.cpp).  ns_xlate_hle_scope is
 * nonzero only on the CPU thread inside an EmulOp/native-op handler whose trapping MSR
 * has DR=1, after XLATE armed; ns_xlate_armed only once armed.  Both zero by default. */
extern "C" volatile uint32_t ns_xlate_hle_scope;
extern "C" volatile uint32_t ns_xlate_armed;
extern "C" volatile uint32_t ns_xlate_static_low_end;
/* #1621 S3 review gap 1 (B-prime, #2847): the host accessor's access direction.  READ sets R;
 * WRITE sets C and refuses a write-protected page; UNKNOWN is a bare pointer
 * (Mac2HostAddr / vm_do_get_real_address), resolved as WRITE first and as READ only if the
 * write is refused for protection.  Only the XLATE branch consumes it. */
#define NS_XL_HLE_INTENT_DEFINED 1
enum { NS_XL_HLE_READ = 0, NS_XL_HLE_WRITE = 1, NS_XL_HLE_UNKNOWN = 2 };
extern "C" uint8 *ns_xlate_hle_host(uint32_t addr, uint32_t width, uint32_t intent);
/* #1621 S3 review gap 3: a page-split host access for a span whose pages the guest maps to
 * non-adjacent frames (op: 0 = guest -> host buffer, 1 = host buffer -> guest, 2 = memset).
 * Each page resolves on its own. */
extern "C" void ns_xlate_hle_bytes(uint32_t guest, uint8 *buf, size_t n, int op);
extern "C" void ns_xlate_hle_copy(uint32_t dest, uint32_t src, size_t n);
extern "C" void ns_xlate_host2mac_note(uint32_t result);
/* True when a sized host access inside a DR=1 HLE handler crosses a 4 KiB page: those
 * pages may live on non-adjacent frames, so the access is split per page.  One load of a
 * zero flag when XLATE is unarmed. */
static inline bool vm_xl_crosses_page(uint32_t a, size_t n)
{
	return n > 1 && (uint64_t)(a & 0xfffu) + n > 0x1000u;
}
#define VM_XL_STRADDLE(a, n) \
	__builtin_expect(ns_xlate_hle_scope != 0 && vm_xl_crosses_page((uint32_t)(a), (n)), 0)
extern "C" uint32_t ns_xlate_host_tail(uint32_t addr, void *caller);
#endif
#endif
#ifndef VM_XL_STRADDLE
#define VM_XL_STRADDLE(a, n) 0
static inline void ns_xlate_hle_bytes(uint32, uint8 *, size_t, int) {}
static inline void ns_xlate_hle_copy(uint32, uint32, size_t) {}
#endif
/* `width` is the extent of the access the CALLER is about to make (0 = unknown, a bare
 * pointer). It feeds only the default-off forge-page redirect's straddle refusal below and
 * never changes the returned address when that gate is off or inactive. */
static inline uint8 * vm_do_get_real_address_intent(vm_addr_t addr, uint32 width, uint32 intent)
{
	uintptr a = vm_wrap_address(addr);
#ifdef SHEEPSHAVER
	/* #1620 T1a W-D (NS_M18_EDP_REDIRECT, default off; one load + not-taken branch when off
	 * or before activation). A host C++ access to the forge EmulatorData page goes to the
	 * live EDP page instead. WHY here: every ReadMacInt/WriteMacInt/Mac2HostAddr/vm_memcpy
	 * resolves through this function (#1620 T0 W-D sites: execute_rfi, the SWI mailbox,
	 * ns_m18_heavy_resume_redirect, OP_IRQ's [KDP+0x67c] post). The result is the PHYSICAL
	 * live page in the NATMEM view (VMBaseDiff + pa) and deliberately skips the paged-MMU
	 * consult below: the redirect already produced the physical address, and the consult
	 * maps EAs, not PAs. Width 0 (a bare pointer) is redirected on its start byte only; a
	 * caller that walks past the page end from such a pointer is NOT established here.
	 * Cost when ON and active: one subtract+compare per host guest-memory access. */
	{
		const int off = ns_edp_redirect_offset((uint32_t)a, width);
		if (__builtin_expect(off != -1, 0)) {
			const unsigned post = ns_m18_vm_shadow_active_flag != 0;
			if (off >= 0) {
				ns_edp_redirect_count[NS_EDP_REDIRECT_W_D][post]++;
				a = (uintptr)ns_edp_redirect_live_edp + (uintptr)off;
				return (uint8 *)(VMBaseDiff + a);
			}
			ns_edp_redirect_straddle[NS_EDP_REDIRECT_W_D]++;
		}
	}
	if (__builtin_expect(ns_kdp_inforec_alias_live_kdp != 0, 0)) {
		uint32_t pa = 0;
		if (ns_kdp_inforec_alias_map(ns_kdp_inforec_alias_live_kdp, (uint32_t)a, width, &pa))
			return (uint8 *)(VMBaseDiff + (uintptr)pa);
	}
	if (__builtin_expect(ns_irp_redirect_live_irp != 0, 0)) {
		uint32_t pa = 0;
		if (ns_irp_redirect_map(ns_irp_redirect_live_irp, (uint32_t)a, width, &pa)) {
			ns_irp_redirect_note_host_hit((uint32_t)a, pa, width);
			return (uint8 *)(VMBaseDiff + (uintptr)pa);
		}
		if (ns_irp_redirect_crosses_edge((uint32_t)a, width))
			ns_irp_redirect_stats.host_straddle++;
	}
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	/* #1621 S3 PR1 (NS_M18_XLATE=1).  Inside an EmulOp/native-op handler
	 * for DR=1 code, a host access uses that code's LOGICAL pointer, so it resolves
	 * through the guest's map: TLB, DBAT, PTE, then the NanoKernel page-list frame the
	 * DSI handler would install (design §2.3; HLE cannot take a DSI itself). */
	if (__builtin_expect(ns_xlate_hle_scope != 0, 0)) {
		/* Review gap 2: a refused page fail-stops inside ns_xlate_hle_host (an HLE handler
		 * cannot take the DSI the guest would), so NULL here means only "not a guest RAM
		 * page" (aperture, MMIO, another thread) and never "refused, try flat". */
		uint8 *xh = ns_xlate_hle_host((uint32_t)a, width, intent);
		if (xh)
			return xh;
	}
	/* #1621 S1a (NS_M18_BLUE_VIEW=low, default off).  A host VM-API access below
	 * 0x00c00000 names a Mac OS LOGICAL low-memory cell (Ticks, the XLM_* block,
	 * the 68k vectors, EmulOp operands...: the #1621 Q5 table), so it goes to the
	 * S1 alias, where every CPU lane's DR=1 access to that cell now lands.  Host
	 * code that means PHYSICAL low memory uses vm_phys_* (which never comes
	 * through here) or names NATMEM directly (ns_m18_lowmem_alias; the OpenPIC
	 * level poke's physical copy).  WHY for every caller and not only inside an
	 * EmulOp handler: the Q5 writers include host-thread ones (the 60 Hz Ticks
	 * bump, the 1 Hz Time, DisableInterrupt's XLM_IRQ_NEST), and a cell written
	 * on one side of the alias and read on the other is the split §3.1 forbids.
	 * Before the paged-MMU consult, which would read the flat world's identity.
	 * Unarmed: one load of a zero flag. */
	if (__builtin_expect(ns_s1_low_armed != 0, 0) && (uint32_t)a < 0x00c00000u) {
		if (__builtin_expect(ns_fl_hle_scope != 0, 0))
			ns_fl_hle_note((uint32_t)addr, width);
		/* #1621 S3 PR1: under XLATE the CPU lanes serve the tail [0x00bfc000,
		 * 0x00c00000) at its real frame, so the alias's private tail is a second
		 * home for those pages; a host access there outside a DR=1 handler is
		 * served at the NK page-list frame (#2847 E2), or fail-stops if the list
		 * cannot resolve it.  S1a alone keeps its private tail. */
		if (__builtin_expect(ns_xlate_armed != 0, 0) && (uint32_t)a >= ns_xlate_static_low_end)
			return (uint8 *)(VMBaseDiff +
			                 ns_xlate_host_tail((uint32_t)a, __builtin_return_address(0)));
		return (uint8 *)(uintptr)(ns_m18_natmem_emu_base + a);
	}
#endif
	/* For a non-identity EA the NK remapped (a DBAT window / softmmu page), translate
	 * to its physical address so the host access lands on phys, not the unmapped
	 * virtual — this is what moves the wall. Identity EAs (V=P, the common case) are
	 * returned unchanged. The gate is a latched global → predicted-not-taken at
	 * default-OFF (★B8: the OFF per-access cost is one load+branch, measured within-noise
	 * by the interp-path microbench). Re-entrancy-guarded inside the consult so the
	 * HTAB walk's PTE reads (already physical) are not re-translated. */
	if (__builtin_expect(g_paged_mmu_active, 0)) {
		a = pml_live_consult_ea((uint32_t)a);
		/* #1151 (NS_VM_PAGE_CENSUS_TOUCH, default-OFF): record which guest pages this
		 * path actually reached, so the FlatPageList census can cross its NON-RESIDENT
		 * rows against pages the guest really touched. Null pointer when unarmed, so the
		 * default cost is one predicted-not-taken load+branch inside a branch that is
		 * itself already off on the paravirtual path. DR=1 gated: marking on a DR=0
		 * real-mode access would conflate a PHYSICAL address with the LOGICAL page of
		 * the same number. COVERAGE: interpreter path only -- a JIT block's inline
		 * NATMEM load never comes through here, so a hit is real but a zero is NOT
		 * proof of no access. */
		if (__builtin_expect(ns_vm_touch_bitmap != 0, 0) &&
		    pml_live_data_translation_on()) {
			const uint32_t pg = ((uint32_t)a - ns_vm_touch_base) >> 12;
			if ((uint32_t)a >= ns_vm_touch_base && pg < ns_vm_touch_pages) {
				ns_vm_touch_bitmap[pg >> 3] |= (unsigned char)(1u << (pg & 7));
				ns_vm_touch_marks++;
			}
		}
	}
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	/* #1621 S0 HLE lane: a host access made FOR the guest code that trapped,
	 * counted by its logical page (the drain recomputes the consult above to find
	 * the frame).  Placed after the consult and past both early returns (the EDP
	 * and #1882 redirects are counted by their own receipts).  Unarmed: one load
	 * of a zero flag. */
	if (__builtin_expect(ns_fl_hle_scope != 0, 0))
		ns_fl_hle_note((uint32_t)addr, width);
#endif
#endif
#if defined(__APPLE__) && defined(__x86_64__) || defined(MEM_BULK)
	extern uint8 gZeroPage[0x3000], gKernelData[0x2000];
#ifndef MEM_BULK
	if (a < 0x3000) return &gZeroPage[a];
#endif
	if ((a & ~0x1fff) == 0x68ffe000 || (a & ~0x1fff) == 0x5fffe000) return &gKernelData[a & 0x1fff];
#endif
	return (uint8 *)(VMBaseDiff + a);
}
#ifndef NS_XL_HLE_INTENT_DEFINED
enum { NS_XL_HLE_READ = 0, NS_XL_HLE_WRITE = 1, NS_XL_HLE_UNKNOWN = 2 };
#endif
/* Reads (and every caller that predates intent) resolve as READ; writers below say WRITE.
 * The intent changes nothing unless XLATE is armed inside a DR=1 handler. */
static inline uint8 * vm_do_get_real_address_width(vm_addr_t addr, uint32 width)
{
	return vm_do_get_real_address_intent(addr, width, NS_XL_HLE_READ);
}
static inline uint8 * vm_do_get_real_address_write(vm_addr_t addr, uint32 width)
{
	return vm_do_get_real_address_intent(addr, width, NS_XL_HLE_WRITE);
}
static inline uint8 * vm_do_get_real_address(vm_addr_t addr)
{
	return vm_do_get_real_address_intent(addr, 0, NS_XL_HLE_UNKNOWN);
}
#if defined(SHEEPSHAVER) && !defined(PPC_JIT_STANDALONE_HARNESS)
/* #1959 NS_LOWMEM_WRITE_OBS (default off; contract in ns_lowmem_write_obs.h).  WHY here: every
 * host-side guest write -- the interpreter's flat stores and every HLE WriteMacInt/vm_memcpy --
 * resolves through vm_do_get_real_address_width(), and that function REMAPS the address when
 * the paged-MMU consult says the NK moved the page.  A remapped write into physical `low`
 * lands on a frame flat code owns as a different logical page, so it is reported with the
 * logical address the caller meant and the physical frame it actually hit.  Off cost: one
 * load and a predicted-not-taken branch per host write.  NOT covered: the NK-window
 * split's straddle helpers (they bypass this function), and host code that writes through a
 * raw pointer it obtained earlier. */
static inline void vm_lmwo_note_write(vm_addr_t addr, const void *m, size_t n)
{
	if (__builtin_expect(ns_lmwo_hook_vm != 0, 0))
		ns_lmwo_hook_vm(NS_LMWO_AGENT_VM_CONSULT, (uint32)addr,
		                (uint32)((uintptr)m - (uintptr)VMBaseDiff), (uint32)n, 0);
}
#else
static inline void vm_lmwo_note_write(vm_addr_t, const void *, size_t) {}
#endif
static inline vm_addr_t vm_do_get_virtual_address(uint8 *addr)
{
	const vm_addr_t r = vm_wrap_address((uintptr)addr - VMBaseDiff);
#if defined(SHEEPSHAVER) && !defined(PPC_JIT_STANDALONE_HARNESS)
	/* #1621 S3 review gap 3 (pointer round-trips): under XLATE a host pointer handed out
	 * inside a DR=1 handler is NATMEM + PHYSICAL, so this inverse yields a physical
	 * address, not the logical one the guest gave.  Counted and named (bounded), never
	 * corrected: the caller's intent (logical or physical) is not known here. */
	if (__builtin_expect(ns_xlate_hle_scope != 0, 0))
		ns_xlate_host2mac_note((uint32_t)r);
#endif
	return r;
}
/* #1621 S3 review gap 3: a scalar host access that straddles a page inside a DR=1 HLE
 * handler is moved byte-wise through ns_xlate_hle_bytes, so each byte lands on the frame the
 * guest maps its page to (two pages of one word can be 0x1000 or 0x360000 apart, E0 table).
 * Big-endian guest order, as vm_do_read/write_memory_N; `reversed` = little-endian. */
static inline uint64 vm_xl_straddle_read(vm_addr_t addr, uint32 n, int reversed)
{
	uint8 b[8];
	ns_xlate_hle_bytes((uint32)addr, b, n, 0);
	uint64 v = 0;
	for (uint32 i = 0; i < n; ++i)
		v = reversed ? (v | ((uint64)b[i] << (8 * i))) : ((v << 8) | b[i]);
	return v;
}
static inline void vm_xl_straddle_write(vm_addr_t addr, uint32 n, uint64 v, int reversed)
{
	uint8 b[8];
	for (uint32 i = 0; i < n; ++i)
		b[i] = reversed ? (uint8)(v >> (8 * i)) : (uint8)(v >> (8 * (n - 1 - i)));
	ns_xlate_hle_bytes((uint32)addr, b, n, 1);
}
/* 32-bit guest EA wrap across 2^32 (Issue #3730): split multi-byte accesses byte-by-byte at
 * (uint32)(addr + i) instead of reading/writing contiguously past NATMEM + 2^32. */
static inline bool vm_ea_wraps_32(vm_addr_t addr, size_t n)
{
	return n > 1 && (uint64)(uint32)addr + (uint64)n > UINT64_C(0x100000000);
}
static inline uint32 vm_read_memory_1(vm_addr_t addr)
{
	if (vm_is_mmio(addr)) return (uint32)MMIOBusRead(addr, 1);
	uint8 * const m = vm_do_get_real_address_width(addr, 1);
	return vm_do_read_memory_1(m);
}
static inline uint64 vm_wrap_read_32(uint32 addr, uint32 n, int reversed)
{
	uint64 v = 0;
	for (uint32 i = 0; i < n; ++i) {
		const uint64 b = (uint8)vm_read_memory_1((vm_addr_t)(uint32)(addr + i));
		v = reversed ? (v | (b << (8u * i))) : ((v << 8u) | b);
	}
	return v;
}
static inline uint32 vm_read_memory_2(vm_addr_t addr)
{
	if (__builtin_expect(vm_ea_wraps_32(addr, 2), 0)) return (uint32)vm_wrap_read_32((uint32)addr, 2, 0);
	if (vm_is_mmio(addr)) return (uint32)MMIOBusRead(addr, 2);
	if (VM_XL_STRADDLE(addr, 2)) return (uint32)vm_xl_straddle_read(addr, 2, 0);
	uint16 * const m = (uint16 *)vm_do_get_real_address_width(addr, 2);
	return vm_do_read_memory_2(m);
}
// The optional receipt carries the host word actually used by a completed
// flat scalar access. Device and split accesses have no single host word.
static inline uint32 vm_read_memory_4(vm_addr_t addr, const void **served = nullptr)
{
	if (served)
		*served = nullptr;
	if (__builtin_expect(vm_ea_wraps_32(addr, 4), 0)) return (uint32)vm_wrap_read_32((uint32)addr, 4, 0);
	if (vm_is_mmio(addr)) return (uint32)MMIOBusRead(addr, 4);
	if (VM_XL_STRADDLE(addr, 4)) return (uint32)vm_xl_straddle_read(addr, 4, 0);
	uint32 * const m = (uint32 *)vm_do_get_real_address_width(addr, 4);
	const uint32 value = vm_do_read_memory_4(m);
	if (served)
		*served = m;
	return value;
}
static inline uint64 vm_read_memory_8(vm_addr_t addr)
{
	if (__builtin_expect(vm_ea_wraps_32(addr, 8), 0)) return vm_wrap_read_32((uint32)addr, 8, 0);
	if (vm_is_mmio(addr)) return MMIOBusRead(addr, 8);
	if (VM_XL_STRADDLE(addr, 8)) return (uint64)vm_xl_straddle_read(addr, 8, 0);
	uint64 * const m = (uint64 *)vm_do_get_real_address_width(addr, 8);
	return vm_do_read_memory_8(m);
}
#ifdef SHEEPSHAVER
/* Explicit guest-physical accessors bypass the paged-MMU consult. Callers must
 * already own a physical address; these helpers do not infer one from an EA and
 * do not dispatch MMIO. Keeping every width/endian form in one family prevents
 * a translated path from falling back to an ordinary EA accessor by accident. */
static inline uint32 vm_phys_read_memory_1(vm_addr_t pa)
{
	return vm_do_read_memory_1((uint8 *)(VMBaseDiff + vm_wrap_address(pa)));
}
static inline uint32 vm_phys_read_memory_2(vm_addr_t pa)
{
	return vm_do_read_memory_2((uint16 *)(VMBaseDiff + vm_wrap_address(pa)));
}
static inline uint32 vm_phys_read_memory_4(vm_addr_t pa)
{
	uintptr a = vm_wrap_address(pa);
	return vm_do_read_memory_4((uint32 *)(VMBaseDiff + a));
}
static inline uint32 vm_phys_read_memory_1_reversed(vm_addr_t pa)
{
	return vm_phys_read_memory_1(pa);
}
static inline uint32 vm_phys_read_memory_2_reversed(vm_addr_t pa)
{
	return vm_do_read_memory_2_reversed((uint16 *)(VMBaseDiff + vm_wrap_address(pa)));
}
static inline uint32 vm_phys_read_memory_4_reversed(vm_addr_t pa)
{
	return vm_do_read_memory_4_reversed((uint32 *)(VMBaseDiff + vm_wrap_address(pa)));
}
static inline void vm_phys_write_memory_1(vm_addr_t pa, uint32 value)
{
	vm_do_write_memory_1((uint8 *)(VMBaseDiff + vm_wrap_address(pa)), value);
}
static inline void vm_phys_write_memory_2(vm_addr_t pa, uint32 value)
{
	vm_do_write_memory_2((uint16 *)(VMBaseDiff + vm_wrap_address(pa)), value);
}
static inline void vm_phys_write_memory_4(vm_addr_t pa, uint32 value)
{
	vm_do_write_memory_4((uint32 *)(VMBaseDiff + vm_wrap_address(pa)), value);
}
static inline void vm_phys_write_memory_1_reversed(vm_addr_t pa, uint32 value)
{
	vm_phys_write_memory_1(pa, value);
}
static inline void vm_phys_write_memory_2_reversed(vm_addr_t pa, uint32 value)
{
	vm_do_write_memory_2_reversed((uint16 *)(VMBaseDiff + vm_wrap_address(pa)), value);
}
static inline void vm_phys_write_memory_4_reversed(vm_addr_t pa, uint32 value)
{
	vm_do_write_memory_4_reversed((uint32 *)(VMBaseDiff + vm_wrap_address(pa)), value);
}
#endif
#define vm_read_memory_1_reversed vm_read_memory_1
static inline uint32 vm_read_memory_2_reversed(vm_addr_t addr)
{
	if (__builtin_expect(vm_ea_wraps_32(addr, 2), 0)) return (uint32)vm_wrap_read_32((uint32)addr, 2, 1);
	if (vm_is_mmio(addr)) return (uint32)__builtin_bswap16((uint16)MMIOBusRead(addr, 2));
	if (VM_XL_STRADDLE(addr, 2)) return (uint32)vm_xl_straddle_read(addr, 2, 1);
	uint16 * const m = (uint16 *)vm_do_get_real_address_width(addr, 2);
	return vm_do_read_memory_2_reversed(m);
}
static inline uint32 vm_read_memory_4_reversed(vm_addr_t addr)
{
	if (__builtin_expect(vm_ea_wraps_32(addr, 4), 0)) return (uint32)vm_wrap_read_32((uint32)addr, 4, 1);
	if (vm_is_mmio(addr)) return (uint32)__builtin_bswap32((uint32)MMIOBusRead(addr, 4));
	if (VM_XL_STRADDLE(addr, 4)) return (uint32)vm_xl_straddle_read(addr, 4, 1);
	uint32 * const m = (uint32 *)vm_do_get_real_address_width(addr, 4);
	return vm_do_read_memory_4_reversed(m);
}
static inline void vm_write_memory_1(vm_addr_t addr, uint32 value)
{
	if (vm_is_mmio(addr)) { MMIOBusWrite(addr, 1, value); return; }
	uint8 * const m = vm_do_get_real_address_write(addr, 1);
	vm_lmwo_note_write(addr, m, 1);
	vm_do_write_memory_1(m, value);
}
static inline void vm_wrap_write_32(uint32 addr, uint32 n, uint64 v, int reversed)
{
	for (uint32 i = 0; i < n; ++i) {
		const uint8 b = (uint8)(reversed ? (v >> (8u * i)) : (v >> (8u * (n - 1u - i))));
		vm_write_memory_1((vm_addr_t)(uint32)(addr + i), b);
	}
}
static inline void vm_write_memory_2(vm_addr_t addr, uint32 value)
{
	if (__builtin_expect(vm_ea_wraps_32(addr, 2), 0)) { vm_wrap_write_32((uint32)addr, 2, value, 0); return; }
	if (vm_is_mmio(addr)) { MMIOBusWrite(addr, 2, value); return; }
	if (VM_XL_STRADDLE(addr, 2)) { vm_xl_straddle_write(addr, 2, value, 0); return; }
	uint16 * const m = (uint16 *)vm_do_get_real_address_write(addr, 2);
	vm_lmwo_note_write(addr, m, 2);
	vm_do_write_memory_2(m, value);
}
// One route implementation for ordinary stores and the one placement shim.
// The completion policy cannot select a different pointer or change the effect.
template<class Completion>
static inline void vm_write_memory_4_effect(vm_addr_t addr, uint32 value, const void **served = nullptr)
{
    if (served)
        *served = nullptr;
    if (__builtin_expect(vm_ea_wraps_32(addr, 4), 0)) {
        vm_wrap_write_32((uint32)addr, 4, value, 0); Completion::unavailable(); return;
    }
    if (vm_is_mmio(addr)) {
        MMIOBusWrite(addr, 4, value); Completion::unavailable(); return;
    }
    if (VM_XL_STRADDLE(addr, 4)) {
        vm_xl_straddle_write(addr, 4, value, 0);
        Completion::unavailable(); return;
    }
    uint32 * const m = (uint32 *)vm_do_get_real_address_write(addr, 4);
    vm_lmwo_note_write(addr, m, 4);
    vm_do_write_memory_4(m, value);
    Completion::stored(addr, m, value);
    if (served)
        *served = m;
}
struct VmOrdinaryWriteCompletion {
    static inline void unavailable() {}
    static inline void stored(vm_addr_t, uint32 *, uint32) {}
};
static inline void vm_write_memory_4(vm_addr_t addr, uint32 value, const void **served = nullptr)
{
    vm_write_memory_4_effect<VmOrdinaryWriteCompletion>(addr, value, served);
}

#ifdef SHEEPSHAVER
#include "fresh_placement_history.hpp"
extern "C" uint32_t ns_ofci_shim_opcode(void);
namespace newsheep { namespace placement {
// Public operation performs the REAL width-aware store. There is no public
// "record destination" callback that could mint history from a claimed pointer.
class VmShimPlacement {
    struct Completion {
        static void unavailable() { history().poison(); }
        static void stored(vm_addr_t addr, uint32 *actual, uint32 value) {
            History &h = history();
            if (!h.open_ || h.poisoned_) return;
            const unsigned root = addr <= UINT32_MAX ?
                h.root_id((uint32_t)addr, uintptr_t(actual), 4) : 0;
            if (!h.segments_ || h.shim_ || !root ||
                !TrampolineLoaderActiveRomIsExactV0228() ||
                addr != TrampolineLoaderShimEntry() ||
                value != ns_ofci_shim_opcode() || vm_do_read_memory_4(actual) != value) {
                h.poison(); return;
            }
            h.shim_span_ = {(uint32_t)addr, 4, 0, uintptr_t(actual), root};
            h.shim_ = true;
        }
    };
public:
    static void store(vm_addr_t addr, uint32 value) {
        vm_write_memory_4_effect<Completion>(addr, value);
    }
};
}}
#endif
static inline void vm_write_memory_8(vm_addr_t addr, uint64 value)
{
	if (__builtin_expect(vm_ea_wraps_32(addr, 8), 0)) { vm_wrap_write_32((uint32)addr, 8, value, 0); return; }
	if (vm_is_mmio(addr)) { MMIOBusWrite(addr, 8, value); return; }
	if (VM_XL_STRADDLE(addr, 8)) { vm_xl_straddle_write(addr, 8, value, 0); return; }
	uint64 * const m = (uint64 *)vm_do_get_real_address_write(addr, 8);
	vm_lmwo_note_write(addr, m, 8);
	vm_do_write_memory_8(m, value);
}
#define vm_write_memory_1_reversed vm_write_memory_1
static inline void vm_write_memory_2_reversed(vm_addr_t addr, uint32 value)
{
	if (__builtin_expect(vm_ea_wraps_32(addr, 2), 0)) { vm_wrap_write_32((uint32)addr, 2, value, 1); return; }
	if (vm_is_mmio(addr)) { MMIOBusWrite(addr, 2, __builtin_bswap16((uint16)value)); return; }
	if (VM_XL_STRADDLE(addr, 2)) { vm_xl_straddle_write(addr, 2, value, 1); return; }
	uint16 * const m = (uint16 *)vm_do_get_real_address_write(addr, 2);
	vm_lmwo_note_write(addr, m, 2);
	vm_do_write_memory_2_reversed(m, value);
}
static inline void vm_write_memory_4_reversed(vm_addr_t addr, uint32 value)
{
	if (__builtin_expect(vm_ea_wraps_32(addr, 4), 0)) { vm_wrap_write_32((uint32)addr, 4, value, 1); return; }
	if (vm_is_mmio(addr)) { MMIOBusWrite(addr, 4, __builtin_bswap32((uint32)value)); return; }
	if (VM_XL_STRADDLE(addr, 4)) { vm_xl_straddle_write(addr, 4, value, 1); return; }
	uint32 * const m = (uint32 *)vm_do_get_real_address_write(addr, 4);
	vm_lmwo_note_write(addr, m, 4);
	vm_do_write_memory_4_reversed(m, value);
}
static inline void *vm_memset(vm_addr_t addr, int c, size_t n)
{
	if (VM_XL_STRADDLE(addr, n)) {
		uint8 byte = (uint8)c;
		ns_xlate_hle_bytes((uint32)addr, &byte, n, 2);
		return vm_do_get_real_address(addr);
	}
	if (__builtin_expect(vm_ea_wraps_32(addr, n), 0)) {
		for (size_t i = 0; i < n; ++i)
			vm_write_memory_1((vm_addr_t)(uint32)((uint32)addr + i), (uint8)c);
		return vm_do_get_real_address(addr);
	}
	uint8 * const m = (uint8 *)vm_do_get_real_address_write(addr, (uint32)n);
	vm_lmwo_note_write(addr, m, n);
	return memset(m, c, n);
}
#ifdef __cplusplus
static inline void *vm_memcpy(void *dest, vm_addr_t src, size_t n)
{
	if (VM_XL_STRADDLE(src, n)) {
		ns_xlate_hle_bytes((uint32)src, (uint8 *)dest, n, 0);
		return dest;
	}
	if (__builtin_expect(vm_ea_wraps_32(src, n), 0)) {
		uint8 *d = (uint8 *)dest;
		for (size_t i = 0; i < n; ++i)
			d[i] = (uint8)vm_read_memory_1((vm_addr_t)(uint32)((uint32)src + i));
		return dest;
	}
	return memcpy(dest, vm_do_get_real_address_width(src, (uint32)n), n);
}
static inline void *vm_memcpy(vm_addr_t dest, const void *src, size_t n)
{
	if (VM_XL_STRADDLE(dest, n)) {
		ns_xlate_hle_bytes((uint32)dest, (uint8 *)src, n, 1);
		return vm_do_get_real_address(dest);
	}
	if (__builtin_expect(vm_ea_wraps_32(dest, n), 0)) {
		const uint8 *s = (const uint8 *)src;
		for (size_t i = 0; i < n; ++i)
			vm_write_memory_1((vm_addr_t)(uint32)((uint32)dest + i), s[i]);
		return vm_do_get_real_address(dest);
	}
	uint8 * const m = vm_do_get_real_address_write(dest, (uint32)n);
	vm_lmwo_note_write(dest, m, n);
	return memcpy(m, src, n);
}
#endif
static inline void *vm_memcpy(vm_addr_t dest, vm_addr_t src, size_t n)
{
	if (VM_XL_STRADDLE(dest, n) || VM_XL_STRADDLE(src, n)) {
		ns_xlate_hle_copy((uint32)dest, (uint32)src, n);
		return vm_do_get_real_address(dest);
	}
	if (__builtin_expect(vm_ea_wraps_32(dest, n) || vm_ea_wraps_32(src, n), 0)) {
		for (size_t i = 0; i < n; ++i) {
			const uint8 b = (uint8)vm_read_memory_1((vm_addr_t)(uint32)((uint32)src + i));
			vm_write_memory_1((vm_addr_t)(uint32)((uint32)dest + i), b);
		}
		return vm_do_get_real_address(dest);
	}
	uint8 * const m = vm_do_get_real_address_write(dest, (uint32)n);
	vm_lmwo_note_write(dest, m, n);
	return memcpy(m, vm_do_get_real_address_width(src, (uint32)n), n);
}
#endif

#endif /* VM_H */
