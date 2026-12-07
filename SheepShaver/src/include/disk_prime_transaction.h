/* #2381: bounded, UNWIRED .Disk Prime prerequisite using landed guest_tlb.
 * This is not a live CPU/HLE binding. Context and backing must be leased by one
 * CPU owner for this ENTIRE synchronous call, including all callbacks and I/O.
 * No callback may execute guest code, yield ownership, remap, retire backing,
 * edit HTAB/BAT/SR state, or admit another map writer. A token check detects
 * some violations; it does not establish that this lease exists in the emulator.
 * At entry, TLB contents must be coherent with captured state: all preceding
 * BAT/SR/SDR1/PTE changes must have invalidated affected entries. EA+PR tags
 * and a token check cannot establish this coherence.
 * No host pointer escapes the call. CPU/HLE/drive-lock binding belongs to #1621.
 */
#ifndef NS_DISK_PRIME_TRANSACTION_H
#define NS_DISK_PRIME_TRANSACTION_H

#include "guest_tlb.h"
#include <stddef.h>
#include <stdint.h>

namespace newsheep { namespace diskprime {

// Experimental bounds, NOT Mac OS limits. The original driver is untouched.
const uint32_t kMaxTransfer = 64u * 1024u;
const uint32_t kIoTrap = 6, kIoVRefNum = 22, kIoBuffer = 32;
const uint32_t kIoReqCount = 36, kIoActCount = 40, kIoPosMode = 44;
const uint32_t kIoWideOffset = 46, kIoParamBytes = 50, kWideParamBytes = 54;
const uint32_t kDcePosition = 16, kDiskInPlace = 3;

struct Context {
	guest_tlb_t *tlb;
	paged_mmu_arch_state_t state; // immutable owner-captured state, not guessed from pointers
	paged_mmu_read_be32_fn read_be32;
	guest_tlb_cas_be32_fn cas_be32;
	guest_tlb_page_list_fn page_list;
	void *opaque;
	// Returns owned, stable RAM for the COMPLETE physical extent, or NULL.
	// Must reject MMIO, ROM, holes, retired backing and disallowed host writes.
	// WRITE spans must also exclude HTAB/PTE/page-list and other mapping metadata:
	// a data/result alias could otherwise change the leased map without a token change.
	uint8_t *(*physical_ram)(void *, uint32_t pa, uint32_t len, bool write);
	uint64_t lease_token;
	bool (*lease_current)(void *, uint64_t);
};

struct Drive {
	void *backend;
	uint32_t status_ea;
	uint64_t start_byte;
	bool read_only, host_write_window;
};

struct Services {
	void *opaque;
	// Host-only lookup from VALIDATED request snapshot; never consult guest PB.
	bool (*find_drive)(void *, int16_t drive_number, Drive *);
	size_t (*read)(void *, void *backend, void *dst, uint64_t offset, size_t len);
	size_t (*write)(void *, void *backend, const void *src, uint64_t offset, size_t len);
};

struct Request {
	uint16_t trap;
	int16_t drive_number;
	uint32_t buffer_ea, length, old_position;
	uint64_t position;
	bool disk_read;
};

enum class Outcome { Refused, Completed, IoError, ContextLostAfterIo };
enum class Refusal {
	None, InvalidContext, ContextLost, Overflow, ExperimentalLimit,
	UnsupportedCommand, Alignment, NoDrive, Offline, MediaReadOnly,
	Aperture, PageListWrite, Nonresident, Protection, ResolveFailed,
	UnbackedPhysical, DiscontiguousBuffer, MappingMismatch, OutputOverlap
};

struct Result {
	Outcome outcome;
	Refusal refusal;
	int16_t os_error;
	Request request;
	bool snapshot_valid, backend_called;
	uint32_t actual;
	// Actual resolver R/C metadata effects may survive refusal; NOT rollback.
	uint64_t rc_updates;
};

// Refusal leaves guest data/PB/DCE untouched and performs no backend I/O.
// The actual resolver may publish R/C and fill TLB entries during admission.
// PAGE_LIST writes are refused even if writable: no pager dirty-state contract.
// Accepted calls use captured host spans and request fields; no flat fallback.
// Output count is 0 for short I/O; position advances only on a full transfer.
// Short/error I/O may already change data/media. actual=0 is the legacy result
// count, NOT proof that the backend physically transferred zero bytes.
// Zero length publishes count 0 and unchanged position, WITHOUT backend I/O.
// Guest completion stub/ioResult and installation are outside this unused API.
Result run(Context &, const Services &, uint32_t pb_ea, uint32_t dce_ea);

} }
#endif
