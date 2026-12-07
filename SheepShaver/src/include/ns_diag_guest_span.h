/*
 *  ns_diag_guest_span.h - may an exit diagnostic dereference this guest pointer? (#2582)
 *
 *  Header-only so main_unix.cpp and the standalone machine-layer test share one predicate
 *  and one [HWINFO-VEC] printer.
 *
 *  WHY (technical): the [HWINFO-VEC] exit dump follows two pointers it reads out of the
 *  guest's NKHWInfo record (+0x10 VectorLookupTable, +0x14 VectorMaskTable).  Those words
 *  are guest data, not a contract: on 2026-10-20 (#2565 trial run T-8; 9.2.2 ISO + v02.28,
 *  VM off, JIT) the whole record at 0x01183000 held unrelated bytes after an authentic
 *  POWERDOWN, +0x10 was 0xaa715b4d, and ReadMacInt16() faulted at host 0x4000aa715b4d.
 *  The process died with SIGSEGV inside Quit(), before NS_EXIT_RAMDUMP and the atexit
 *  summaries ([ADB-KEY] summary, [DUMP-DONE]) were written.
 *  The plain "inside RAMBase..RAMSize" bound (ns_guest_ram_readable) is the wrong
 *  predicate here: in every healthy run these pointers are 0x68feff80/0x68feff40, the NK's
 *  logical alias of low memory, which lies outside guest RAM yet is host-mapped and reads
 *  fine.  A RAM bound would silently blank the normal dump.  So this asks the question the
 *  fault actually answers -- is the host page that ReadMacInt*() would touch mapped and
 *  readable? -- page by page, through the caller's own guest->host resolver.
 *  Device windows are refused outright: a read there goes to MMIOBusRead() and can change
 *  device state (a VIA/Cuda register read is not side-effect free), which a diagnostic
 *  printing at exit must never do.
 *  WHY (plain): a print-only diagnostic must not be able to crash a run that shut down
 *  cleanly and take that run's evidence with it.
 *
 *  DOES NOT ESTABLISH: that the bytes read are meaningful (a mapped garbage pointer still
 *  prints garbage -- the record's own values say so); that the mapping stays put after the
 *  probe (nothing unmaps these views while Quit() runs these dumps, see host_mapping_probe.h);
 *  or anything about the NK-window straddle reader (VM_NKS_STRADDLE), which ReadMacInt*()
 *  may take instead of the resolved address for a span crossing that window.
 */
#ifndef NS_DIAG_GUEST_SPAN_H
#define NS_DIAG_GUEST_SPAN_H

#include <stdint.h>
#include <stdio.h>
#include "host_mapping_probe.h"

/* How the caller turns a guest address into the host pointer ReadMacInt*() would load
 * from, and which guest addresses are device windows.  Function pointers so the test can
 * supply a synthetic arena; production passes the vm.hpp resolver and vm_is_mmio(). */
typedef uint8_t *(*ns_diag_resolve_fn)(uint32_t guest);
typedef bool (*ns_diag_is_device_fn)(uint32_t guest);

static inline bool ns_diag_guest_span_readable(uint32_t addr, uint32_t len,
                                               ns_diag_resolve_fn resolve,
                                               ns_diag_is_device_fn is_device)
{
	if (len == 0) return true;
	const uint64_t end = (uint64_t)addr + len;
	if (end > 0x100000000ull) return false;          /* wraps the 32-bit guest space */
	if (!resolve) return false;
	/* Page by page: the resolver may remap each guest page independently (paged-MMU
	 * consult), so one host probe over [resolve(addr), +len) would test the wrong bytes
	 * for a span that crosses a page boundary. */
	for (uint64_t cur = addr; cur < end; ) {
		uint64_t next = (cur & ~(uint64_t)0xfff) + 0x1000;
		if (next > end) next = end;
		const uint32_t n = (uint32_t)(next - cur);
		/* Every byte, not just the ends: device windows are hull ranges as small as
		 * 0x100 bytes and not page-aligned (ata-dbdma 0xf3008800+0x100), so an end-point
		 * check could step over one.  O(len) cheap compares; meant for small spans. */
		if (is_device) {
			for (uint64_t b = cur; b < next; b++)
				if (is_device((uint32_t)b)) return false;
		}
		uint8_t *host = resolve((uint32_t)cur);
		if (!host || !ns_host_span_readable((uintptr_t)host, n))
			return false;
		cur = next;
	}
	return true;
}

/* The guest readers the [HWINFO-VEC] printer uses.  `readable` gates every dereference. */
struct NsDiagGuestReader {
	uint32_t (*read16)(uint32_t guest);
	uint32_t (*read32)(uint32_t guest);
	bool (*readable)(uint32_t guest, uint32_t len);
};

/* [HWINFO-VEC]: dump the NKHWInfo vector tables (InfoRecords.a:428; +0x10 short[64],
 * +0x14 long[32]).  Output for a readable pointer is byte-identical to the pre-#2582
 * inline printer.  An unreadable pointer is NAMED and not dereferenced, and the census line
 * says UNMEASURED instead of printing a 0 count that would read as "tables EMPTY". */
static inline void ns_diag_dump_hwinfo_vectors(FILE *out, uint32_t vlt, uint32_t vmt,
                                               const NsDiagGuestReader &r)
{
	/* Whole table extent, checked once: the census loops below read all 64/32 entries,
	 * not just the 16/8 that are printed. */
	const bool vlt_ok = vlt && r.readable(vlt, 64 * 2);
	const bool vmt_ok = vmt && r.readable(vmt, 32 * 4);
	fprintf(out, "[HWINFO-VEC] VectorLookupTable @0x%08x (short*): ", vlt);
	if (vlt_ok) { for (int i = 0; i < 16; i++)
			fprintf(out, "%04x ", (unsigned)r.read16(vlt + i * 2)); }
	else if (vlt)
		fprintf(out, "<unreadable: no host mapping or device window; not dereferenced (#2582)>");
	fprintf(out, "\n[HWINFO-VEC] VectorMaskTable   @0x%08x (long*) : ", vmt);
	if (vmt_ok) { for (int i = 0; i < 8; i++)
			fprintf(out, "%08x ", (unsigned)r.read32(vmt + i * 4)); }
	else if (vmt)
		fprintf(out, "<unreadable: no host mapping or device window; not dereferenced (#2582)>");
	fprintf(out, "\n");
	if ((vlt && !vlt_ok) || (vmt && !vmt_ok)) {
		fprintf(out, "[HWINFO-VEC] non-zero: UNMEASURED (lookup=%s mask=%s) -- an unreadable "
		        "table pointer is not an empty table\n",
		        vlt ? (vlt_ok ? "readable" : "UNREADABLE") : "null",
		        vmt ? (vmt_ok ? "readable" : "UNREADABLE") : "null");
		return;
	}
	int vlt_nz = 0, vmt_nz = 0;
	for (int i = 0; vlt && i < 64; i++) if (r.read16(vlt + i * 2)) vlt_nz++;
	for (int i = 0; vmt && i < 32; i++) if (r.read32(vmt + i * 4)) vmt_nz++;
	fprintf(out, "[HWINFO-VEC] non-zero: lookup %d/64 entries, mask %d/32 "
	        "=> tables %s\n", vlt_nz, vmt_nz,
	        (vlt_nz || vmt_nz) ? "POPULATED" : "EMPTY (nothing for the NK to iterate)");
}

#endif
