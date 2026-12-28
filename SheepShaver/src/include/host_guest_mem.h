/*
 * host_guest_mem.h - Page-validated guest memory helpers for host services.
 *
 * Wraps Uc3GuestMemOps and Uc3PeerPageFilter so every host bridge enforces
 * 4 KiB page validation, optional stricter LowMem floors on both logical guest
 * addresses and resolved backing physical addresses, UnClassic peer physical
 * page isolation, and coalesced writable chunk collection.
 *
 * Security boundary: no guest pointer is retained beyond the call. All
 * destination pages are validated before any byte is copied.
 *
 * C++11 and C++17 safe. Non-__APPLE__ builds fail closed (return false).
 */
#ifndef HOST_GUEST_MEM_H
#define HOST_GUEST_MEM_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <vector>

#include "unclassic_sessions_mem.h"
#ifndef __APPLE__
struct Uc3PeerPageFilter;
#endif

struct HostGuestChunk {
	uint8_t *host_ptr;
	uint32_t offset;
	uint32_t len;
};

struct HostGuestMemPolicy {
	uint32_t min_guest_addr;
	uint32_t min_backing_pa;
	bool use_uc3_validate_range;

	HostGuestMemPolicy(uint32_t min_guest = 0u,
	                   uint32_t min_pa = 0u,
	                   bool use_validate_range = false)
	    : min_guest_addr(min_guest),
	      min_backing_pa(min_pa),
	      use_uc3_validate_range(use_validate_range) {}
};

static inline bool ns_host_guest_check_min_addr(uint32_t addr, uint32_t len, uint32_t min_addr)
{
	if (len == 0u || uint64_t(addr) + uint64_t(len) > 0x100000000ULL)
		return false;
	return addr >= min_addr;
}

static inline void ns_host_guest_copy_to_chunks(
	const std::vector<HostGuestChunk> &chunks,
	const uint8_t *src,
	uint32_t len)
{
	if (!src || len == 0u)
		return;
	uint32_t copied = 0u;
	for (size_t i = 0; i < chunks.size(); ++i) {
		if (copied >= len)
			break;
		const HostGuestChunk &c = chunks[i];
		if (!c.host_ptr || c.offset > len)
			break;
		const uint32_t rem = len - copied;
		const uint32_t max_off = len - c.offset;
		uint32_t n = c.len < rem ? c.len : rem;
		if (n > max_off)
			n = max_off;
		memcpy(c.host_ptr, src + c.offset, n);
		copied += n;
	}
}

static inline bool ns_host_guest_collect_write_chunks(
	const Uc3GuestMemOps *mem_ops,
	const Uc3PeerPageFilter *peer_pages,
	uint32_t guest_addr,
	uint32_t total_len,
	const HostGuestMemPolicy &policy,
	std::vector<HostGuestChunk> *out_chunks)
{
#ifdef __APPLE__
	if (!out_chunks || !mem_ops || !mem_ops->access_ex)
		return false;
	out_chunks->clear();
	if (total_len == 0u || uint64_t(guest_addr) + uint64_t(total_len) > 0x100000000ULL)
		return false;
	if (policy.min_guest_addr > 0u &&
	    !ns_host_guest_check_min_addr(guest_addr, total_len, policy.min_guest_addr))
		return false;

	Uc3GuestMem mem;
	mem.set_ops(*mem_ops);
	if (policy.use_uc3_validate_range) {
		if (mem.validateGuestRange(guest_addr, total_len, true, peer_pages, nullptr) != UC3_ERR_NONE)
			return false;
	} else {
		if (mem.checkForbiddenRange(guest_addr, total_len) != UC3_ERR_NONE)
			return false;
	}

	uint32_t cur = guest_addr;
	uint32_t rem = total_len;
	uint32_t off = 0u;
	while (rem > 0u) {
		const uint32_t page_rem =
		    (uint32_t)Uc3GuestMem::kPageSize - (cur & (uint32_t)(Uc3GuestMem::kPageSize - 1u));
		const uint32_t chunk = rem < page_rem ? rem : page_rem;
		uint16_t err = UC3_ERR_NONE;
		uint32_t backing_pa = 0u;
		uint8_t *dst = mem.resolveGuestChunk(cur, chunk, true, &err, &backing_pa, nullptr);
		if (!dst) {
			out_chunks->clear();
			return false;
		}
		if (policy.min_backing_pa > 0u &&
		    !ns_host_guest_check_min_addr(backing_pa, chunk, policy.min_backing_pa)) {
			out_chunks->clear();
			return false;
		}
		if (peer_pages && peer_pages->contains(backing_pa >> 12)) {
			out_chunks->clear();
			return false;
		}
		if (!out_chunks->empty()) {
			HostGuestChunk &prev = out_chunks->back();
			if (prev.host_ptr + prev.len == dst && prev.offset + prev.len == off) {
				prev.len += chunk;
			} else {
				HostGuestChunk next_chunk;
				next_chunk.host_ptr = dst;
				next_chunk.offset = off;
				next_chunk.len = chunk;
				out_chunks->push_back(next_chunk);
			}
		} else {
			HostGuestChunk first_chunk;
			first_chunk.host_ptr = dst;
			first_chunk.offset = off;
			first_chunk.len = chunk;
			out_chunks->push_back(first_chunk);
		}
		cur += chunk;
		off += chunk;
		rem -= chunk;
	}
	return true;
#else
	(void)mem_ops;
	(void)peer_pages;
	(void)guest_addr;
	(void)total_len;
	(void)policy;
	(void)out_chunks;
	return false;
#endif
}

static inline bool ns_host_guest_read(
	const Uc3GuestMemOps *mem_ops,
	const Uc3PeerPageFilter *peer_pages,
	uint32_t guest_addr,
	uint32_t len,
	const HostGuestMemPolicy &policy,
	std::vector<uint8_t> *out)
{
#ifdef __APPLE__
	if (!out || len == 0u || !mem_ops || !mem_ops->access_ex)
		return false;
	if (uint64_t(guest_addr) + uint64_t(len) > 0x100000000ULL)
		return false;
	if (policy.min_guest_addr > 0u &&
	    !ns_host_guest_check_min_addr(guest_addr, len, policy.min_guest_addr))
		return false;

	Uc3GuestMem mem;
	mem.set_ops(*mem_ops);
	if (policy.use_uc3_validate_range) {
		if (mem.validateGuestRange(guest_addr, len, false, peer_pages, nullptr) != UC3_ERR_NONE)
			return false;
		if (policy.min_backing_pa == 0u) {
			out->assign(len, 0u);
			if (!mem.readGuestBytes(guest_addr, out->data(), len, peer_pages)) {
				out->clear();
				return false;
			}
			return true;
		}
	} else {
		if (mem.checkForbiddenRange(guest_addr, len) != UC3_ERR_NONE)
			return false;
	}

	/* Validate and resolve every 4 KiB page before allocating `out` so an
	 * unmapped or oversized guest len cannot trigger a pre-validation DoS. */
	struct ReadChunk {
		const uint8_t *ptr;
		uint32_t len;
	};
	std::vector<ReadChunk> chunks;
	uint32_t cur = guest_addr;
	uint32_t rem = len;
	while (rem > 0u) {
		const uint32_t page_rem =
		    (uint32_t)Uc3GuestMem::kPageSize - (cur & (uint32_t)(Uc3GuestMem::kPageSize - 1u));
		const uint32_t chunk = rem < page_rem ? rem : page_rem;
		uint16_t err = UC3_ERR_NONE;
		uint32_t backing_pa = 0u;
		const uint8_t *src = mem.resolveGuestChunk(cur, chunk, false, &err, &backing_pa, nullptr);
		if (!src) {
			out->clear();
			return false;
		}
		if (policy.min_backing_pa > 0u &&
		    !ns_host_guest_check_min_addr(backing_pa, chunk, policy.min_backing_pa)) {
			out->clear();
			return false;
		}
		if (peer_pages && peer_pages->contains(backing_pa >> 12)) {
			out->clear();
			return false;
		}
		if (!chunks.empty() && chunks.back().ptr + chunks.back().len == src) {
			chunks.back().len += chunk;
		} else {
			ReadChunk rc;
			rc.ptr = src;
			rc.len = chunk;
			chunks.push_back(rc);
		}
		cur += chunk;
		rem -= chunk;
	}

	out->resize(len);
	uint32_t off = 0u;
	for (size_t i = 0; i < chunks.size(); ++i) {
		memcpy(out->data() + off, chunks[i].ptr, chunks[i].len);
		off += chunks[i].len;
	}
	return true;
#else
	(void)mem_ops;
	(void)peer_pages;
	(void)guest_addr;
	(void)len;
	(void)policy;
	(void)out;
	return false;
#endif
}

static inline bool ns_host_guest_write(
	const Uc3GuestMemOps *mem_ops,
	const Uc3PeerPageFilter *peer_pages,
	uint32_t guest_addr,
	const uint8_t *data,
	uint32_t len,
	const HostGuestMemPolicy &policy)
{
#ifdef __APPLE__
	if (!data || len == 0u || !mem_ops || !mem_ops->access_ex)
		return false;
	if (uint64_t(guest_addr) + uint64_t(len) > 0x100000000ULL)
		return false;
	if (policy.min_guest_addr > 0u &&
	    !ns_host_guest_check_min_addr(guest_addr, len, policy.min_guest_addr))
		return false;

	if (policy.use_uc3_validate_range && policy.min_backing_pa == 0u) {
		Uc3GuestMem mem;
		mem.set_ops(*mem_ops);
		/* Validate every destination page before copying a single byte. */
		if (mem.validateGuestRange(guest_addr, len, true, peer_pages, nullptr) != UC3_ERR_NONE)
			return false;
		return mem.writeGuestBytes(guest_addr, data, len, peer_pages);
	}

	std::vector<HostGuestChunk> chunks;
	if (!ns_host_guest_collect_write_chunks(mem_ops, peer_pages, guest_addr, len, policy, &chunks))
		return false;
	ns_host_guest_copy_to_chunks(chunks, data, len);
	return true;
#else
	(void)mem_ops;
	(void)peer_pages;
	(void)guest_addr;
	(void)data;
	(void)len;
	(void)policy;
	return false;
#endif
}

#endif /* HOST_GUEST_MEM_H */
