#include "disk_prime_transaction.h"
#include <cstring>
#include <limits>

namespace newsheep { namespace diskprime { namespace {

const unsigned kMaxChunks = kMaxTransfer / 4096u + 1u;
struct Chunk { uint32_t ea, pa, len; uint8_t *host; };
struct Span {
	Chunk chunks[kMaxChunks]; unsigned count;
	uint8_t *at(uint32_t ea) const {
		for (unsigned i = 0; i < count; ++i)
			if (ea >= chunks[i].ea && ea - chunks[i].ea < chunks[i].len)
				return chunks[i].host + (ea - chunks[i].ea);
		return NULL;
	}
	uint64_t be(uint32_t ea, unsigned bytes) const {
		uint64_t v = 0;
		for (unsigned i = 0; i < bytes; ++i) v = (v << 8) | *at(ea + i);
		return v;
	}
	void put32(uint32_t ea, uint32_t v) const {
		for (unsigned i = 0; i < 4; ++i) *at(ea + i) = uint8_t(v >> (24 - 8 * i));
	}
};

class Transaction {
	Context &c;
	const Services &s;
	Result r;
	uint64_t rc_before;
	Span pb, position, count_out, position_out, data;
	Drive drive;
	uint32_t pb_ea, position_ea;

	bool refuse(Refusal why, int16_t error = -50) {
		r.refusal = why; r.os_error = error; return false;
	}
	bool lease() { return c.lease_current(c.opaque, c.lease_token); }
	bool span(uint32_t ea, uint32_t len, bool write, Span &out) {
		out.count = 0;
		if (uint64_t(ea) + len > 0x100000000ULL) return refuse(Refusal::Overflow);
		uint32_t done = 0;
		while (done < len) {
			const uint32_t addr = ea + done;
			const uint32_t n = (len - done < 4096u - (addr & 4095u))
				? len - done : 4096u - (addr & 4095u);
			if (out.count == kMaxChunks) return refuse(Refusal::ExperimentalLimit);
			// Reject declared host apertures even in REAL mode or with a stale hit.
			// A REAL physical offset is not itself permission to touch MMIO/ROM.
			if (guest_tlb_find_aperture(c.tlb, addr) >= 0)
				return refuse(Refusal::Aperture);
			uint32_t pa = 0;
			const guest_tlb_resolve_status_t status = guest_tlb_resolve_effective(
				c.tlb, &c.state, addr, write, c.read_be32, c.cas_be32,
				c.page_list, c.opaque, &pa);
			switch (status) {
			case GUEST_TLB_RESOLVE_REAL: case GUEST_TLB_RESOLVE_TLB:
			case GUEST_TLB_RESOLVE_MAP: break;
			case GUEST_TLB_RESOLVE_PAGE_LIST:
				if (write) return refuse(Refusal::PageListWrite);
				break;
			case GUEST_TLB_RESOLVE_APERTURE: return refuse(Refusal::Aperture);
			case GUEST_TLB_RESOLVE_REFUSED_NONRESIDENT: return refuse(Refusal::Nonresident);
			case GUEST_TLB_RESOLVE_REFUSED_PROTECTION: return refuse(Refusal::Protection);
			default: return refuse(Refusal::ResolveFailed);
			}
			if (uint64_t(pa) + n > 0x100000000ULL) return refuse(Refusal::Overflow);
			uint8_t *host = c.physical_ram(c.opaque, pa, n, write);
			if (!host) return refuse(Refusal::UnbackedPhysical);
			out.chunks[out.count++] = Chunk{addr, pa, n, host};
			done += n;
		}
		return true;
	}
	bool output_matches(const Span &input, const Span &output, uint32_t ea) {
		for (unsigned i = 0; i < 4; ++i)
			if (input.at(ea + i) != output.at(ea + i))
				return refuse(Refusal::MappingMismatch);
		return true;
	}
	bool prepare(uint32_t dce_ea) {
		if (!c.tlb || !c.read_be32 || !c.cas_be32 || !c.physical_ram ||
			!c.lease_current || !c.lease_token || !s.find_drive || !s.read || !s.write)
			return refuse(Refusal::InvalidContext);
		if (!lease()) return refuse(Refusal::ContextLost);
		if (uint64_t(dce_ea) + kDcePosition + 4 > 0x100000000ULL)
			return refuse(Refusal::Overflow);
		position_ea = dce_ea + kDcePosition;
		if (!span(pb_ea, kIoParamBytes, false, pb)) return false;
		const bool wide = (pb.be(pb_ea + kIoPosMode, 2) & 0x100u) != 0;
		if (wide && !span(pb_ea, kWideParamBytes, false, pb)) return false;
		if (!span(position_ea, 4, false, position)) return false;
		r.request.trap = uint16_t(pb.be(pb_ea + kIoTrap, 2));
		r.request.drive_number = int16_t(pb.be(pb_ea + kIoVRefNum, 2));
		r.request.buffer_ea = uint32_t(pb.be(pb_ea + kIoBuffer, 4));
		r.request.length = uint32_t(pb.be(pb_ea + kIoReqCount, 4));
		r.request.old_position = uint32_t(position.be(position_ea, 4));
		r.request.position = wide ? pb.be(pb_ea + kIoWideOffset, 8) : r.request.old_position;
		r.request.disk_read = (r.request.trap & 0xffu) == 2u;
		r.snapshot_valid = true;
		if ((r.request.trap & 0xffu) != 2u && (r.request.trap & 0xffu) != 3u)
			return refuse(Refusal::UnsupportedCommand);
		if (r.request.length > kMaxTransfer) return refuse(Refusal::ExperimentalLimit);
		if ((r.request.length | r.request.position) & 511u) return refuse(Refusal::Alignment);
		if (!s.find_drive(s.opaque, r.request.drive_number, &drive) || !drive.backend)
			return refuse(Refusal::NoDrive, -56);
		if (drive.host_write_window) return refuse(Refusal::Offline, -65);
		if (!r.request.disk_read && drive.read_only) return refuse(Refusal::MediaReadOnly, -44);
		if (uint64_t(drive.status_ea) + kDiskInPlace + 1 > 0x100000000ULL)
			return refuse(Refusal::Overflow);
		Span status;
		if (!span(drive.status_ea + kDiskInPlace, 1, false, status)) return false;
		if (!status.be(drive.status_ea + kDiskInPlace, 1)) return refuse(Refusal::Offline, -65);
		const uint64_t max_offset = uint64_t(std::numeric_limits<int64_t>::max());
		if (drive.start_byte > max_offset || r.request.position > max_offset - drive.start_byte ||
			r.request.length > max_offset - drive.start_byte - r.request.position ||
			uint64_t(r.request.old_position) + r.request.length > 0xffffffffULL)
			return refuse(Refusal::Overflow);
		if (!span(r.request.buffer_ea, r.request.length, r.request.disk_read, data)) return false;
		// Existing backend accepts one host pointer. Segmented records are fine;
		// segmented DATA must be host-contiguous or refused before any transfer.
		for (unsigned i = 1; i < data.count; ++i)
			if (reinterpret_cast<uintptr_t>(data.chunks[i - 1].host) + data.chunks[i - 1].len !=
				reinterpret_cast<uintptr_t>(data.chunks[i].host))
				return refuse(Refusal::DiscontiguousBuffer);
		if (!span(pb_ea + kIoActCount, 4, true, count_out) ||
			!output_matches(pb, count_out, pb_ea + kIoActCount)) return false;
		if (!span(position_ea, 4, true, position_out) ||
			!output_matches(position, position_out, position_ea)) return false;
		// Result words must have separate backing. Applying two incompatible
		// values to an aliased word is not a completion contract this spike admits.
		for (unsigned i = 0; i < 4; ++i)
			for (unsigned j = 0; j < 4; ++j)
				if (count_out.at(pb_ea + kIoActCount + i) == position_out.at(position_ea + j))
					return refuse(Refusal::OutputOverlap);
		if (!lease()) return refuse(Refusal::ContextLost);
		return true;
	}

public:
	Transaction(Context &context, const Services &services, uint32_t p)
		: c(context), s(services), r{}, rc_before(c.tlb ? c.tlb->stats.rc_updates : 0),
		  drive{}, pb_ea(p), position_ea(0) { r.outcome = Outcome::Refused; }
	Result execute(uint32_t dce_ea) {
		if (prepare(dce_ea)) {
			size_t actual = 0;
			if (r.request.length) {
				r.backend_called = true;
				const uint64_t offset = drive.start_byte + r.request.position;
				actual = r.request.disk_read
					? s.read(s.opaque, drive.backend, data.chunks[0].host, offset, r.request.length)
					: s.write(s.opaque, drive.backend, data.chunks[0].host, offset, r.request.length);
			}
			// Losing the required lease AFTER I/O is a caller contract violation,
			// not a no-I/O refusal. Never write results through that stale span.
			if (!lease()) {
				r.outcome = r.backend_called ? Outcome::ContextLostAfterIo : Outcome::Refused;
				r.refusal = Refusal::ContextLost;
				r.os_error = -50;
			} else {
				const bool full = actual == r.request.length;
				r.actual = full ? r.request.length : 0;
				count_out.put32(pb_ea + kIoActCount, r.actual);
				if (full) position_out.put32(position_ea, r.request.old_position + r.actual);
				r.outcome = full ? Outcome::Completed : Outcome::IoError;
				r.os_error = full ? 0 : (r.request.disk_read ? -19 : -20);
			}
		}
		r.rc_updates = c.tlb ? c.tlb->stats.rc_updates - rc_before : 0;
		return r;
	}
};

} // anonymous namespace

Result run(Context &c, const Services &s, uint32_t pb, uint32_t dce)
{
	return Transaction(c, s, pb).execute(dce);
}

} }
