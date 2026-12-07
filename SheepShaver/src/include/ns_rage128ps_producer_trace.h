#ifndef NS_RAGE128PS_PRODUCER_TRACE_H
#define NS_RAGE128PS_PRODUCER_TRACE_H

#include <stddef.h>
#include <stdint.h>

/*
 * Exact identities from the stock ATI Rage 128 3D Accelerator 6.4.2 data
 * fork (SHA-256 edb14d9e9f34b0dc5346cebff37c9249acd53c32a0dbff3d3fbf0acabc9046d6).
 * This is deliberately an all-or-nothing executable locator: accepting one
 * convenient opcode would let an unrelated stwbrx masquerade as a PM4 author.
 */
enum NsRage128PsProducerSite {
	NS_RAGE128PS_PRODUCER_A = 0,
	NS_RAGE128PS_PRODUCER_B = 1,
	NS_RAGE128PS_PRODUCER_C = 2,
	NS_RAGE128PS_PRODUCER_SITE_COUNT = 3
};

typedef bool (*NsRage128PsRead32)(void *opaque, uint32_t address,
	                              uint32_t *value);

struct NsRage128PsProducerSiteDesc {
	uint32_t signature_offset;
	uint32_t opcode_offset;
	uint32_t prologue_offset;
	uint32_t post_offset;
	uint32_t completion_offset;
	uint32_t opcode;
};

static inline const NsRage128PsProducerSiteDesc &
ns_rage128ps_producer_site_desc(unsigned site)
{
	static const NsRage128PsProducerSiteDesc sites[NS_RAGE128PS_PRODUCER_SITE_COUNT] = {
		{ 0x00002c0cu, 0x00002c1cu, 0x00002940u, 0x00002c2cu, 0x00002e9cu, 0x614a9400u },
		{ 0x00007420u, 0x00007430u, 0x00007190u, 0x00007440u, 0x000075ecu, 0x614a9400u },
		{ 0x00071884u, 0x00071894u, 0x000717b0u, 0x0007189cu, 0x00071a88u, 0x60009a00u }
	};
	return sites[site];
}

static inline const uint32_t *
ns_rage128ps_producer_signature(unsigned site)
{
	static const uint32_t signatures[NS_RAGE128PS_PRODUCER_SITE_COUNT][8] = {
		{ 0x391f0008u, 0x5508809eu, 0x813a0114u, 0x650ac000u,
		  0x614a9400u, 0x39090004u, 0x911a0114u, 0x7d404d2cu },
		{ 0x38830008u, 0x5484809eu, 0x80bf0114u, 0x648ac000u,
		  0x614a9400u, 0x38850004u, 0x909f0114u, 0x7d402d2cu },
		{ 0x381ffffcu, 0x5400809eu, 0x38630004u, 0x6400c000u,
		  0x60009a00u, 0x7c001d2cu, 0x2c170010u, 0x38000003u }
	};
	return signatures[site];
}

static inline bool
ns_rage128ps_producer_read_eq(NsRage128PsRead32 read32, void *opaque,
	                           uint32_t address, uint32_t expected)
{
	uint32_t value = 0;
	return read32 != NULL && read32(opaque, address, &value) && value == expected;
}

static inline bool
ns_rage128ps_producer_verify_base(NsRage128PsRead32 read32, void *opaque,
	                               uint32_t base)
{
	for (unsigned site = 0; site < NS_RAGE128PS_PRODUCER_SITE_COUNT; ++site) {
		const NsRage128PsProducerSiteDesc &desc =
		    ns_rage128ps_producer_site_desc(site);
		const uint32_t *signature = ns_rage128ps_producer_signature(site);
		if (base > UINT32_MAX - desc.signature_offset ||
		    base > UINT32_MAX - desc.prologue_offset)
			return false;
		for (unsigned word = 0; word < 8; ++word) {
			const uint32_t address = base + desc.signature_offset + word * 4u;
			if (!ns_rage128ps_producer_read_eq(read32, opaque, address,
			                                    signature[word]))
				return false;
		}
		if (!ns_rage128ps_producer_read_eq(read32, opaque,
		                                    base + desc.prologue_offset,
		                                    0x7c0802a6u))
			return false;
	}
	return true;
}

static inline bool
ns_rage128ps_producer_identify_candidate(NsRage128PsRead32 read32, void *opaque,
	                                      uint32_t candidate_pc,
	                                      uint32_t *base_out,
	                                      unsigned *site_out)
{
	for (unsigned site = 0; site < NS_RAGE128PS_PRODUCER_SITE_COUNT; ++site) {
		const NsRage128PsProducerSiteDesc &desc =
		    ns_rage128ps_producer_site_desc(site);
		if (candidate_pc < desc.opcode_offset ||
		    !ns_rage128ps_producer_read_eq(read32, opaque, candidate_pc,
		                                    desc.opcode))
			continue;
		const uint32_t base = candidate_pc - desc.opcode_offset;
		if (!ns_rage128ps_producer_verify_base(read32, opaque, base))
			continue;
		if (base_out != NULL)
			*base_out = base;
		if (site_out != NULL)
			*site_out = site;
		return true;
	}
	return false;
}

static inline bool
ns_rage128ps_producer_block_has_target(uint32_t base, uint32_t block_pc,
	                                    uint32_t instruction_count)
{
	const uint64_t end = (uint64_t)block_pc + (uint64_t)instruction_count * 4u;
	if (instruction_count == 0 || end > (uint64_t)UINT32_MAX + 1u)
		return false;
	for (unsigned site = 0; site < NS_RAGE128PS_PRODUCER_SITE_COUNT; ++site) {
		const NsRage128PsProducerSiteDesc &desc =
		    ns_rage128ps_producer_site_desc(site);
		const uint32_t offsets[3] = {
			desc.opcode_offset, desc.post_offset, desc.completion_offset
		};
		for (unsigned i = 0; i < 3; ++i) {
			const uint64_t target = (uint64_t)base + offsets[i];
			if (target >= block_pc && target < end)
				return true;
		}
	}
	return false;
}

static inline uint32_t ns_rage128ps_bswap32(uint32_t value)
{
	return ((value & 0x000000ffu) << 24u) |
	       ((value & 0x0000ff00u) << 8u) |
	       ((value & 0x00ff0000u) >> 8u) |
	       ((value & 0xff000000u) >> 24u);
}

static inline bool
ns_rage128ps_producer_read_prefix(NsRage128PsRead32 read32, void *opaque,
	                               uint32_t address, uint32_t *words,
	                               unsigned word_count)
{
	if (read32 == NULL || words == NULL ||
	    (word_count != 0 && address > UINT32_MAX - (word_count - 1u) * 4u))
		return false;
	for (unsigned word = 0; word < word_count; ++word) {
		if (!read32(opaque, address + word * 4u, &words[word]))
			return false;
	}
	return true;
}

#endif
