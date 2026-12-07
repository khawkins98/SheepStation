#include "ns_rage128ps_producer_trace.h"

#include <stdio.h>
#include <string.h>

struct Image {
	uint32_t base;
	uint32_t words[0x72000u / 4u];
};

static bool read_image(void *opaque, uint32_t address, uint32_t *value)
{
	Image *image = static_cast<Image *>(opaque);
	if (address < image->base || (address & 3u) != 0u)
		return false;
	const uint32_t offset = address - image->base;
	if (offset >= sizeof(image->words))
		return false;
	*value = image->words[offset / 4u];
	return true;
}

static void write_image(Image *image, uint32_t offset, uint32_t value)
{
	image->words[offset / 4u] = value;
}

static void populate(Image *image)
{
	memset(image->words, 0, sizeof(image->words));
	for (unsigned site = 0; site < NS_RAGE128PS_PRODUCER_SITE_COUNT; ++site) {
		const NsRage128PsProducerSiteDesc &desc =
		    ns_rage128ps_producer_site_desc(site);
		const uint32_t *signature = ns_rage128ps_producer_signature(site);
		for (unsigned word = 0; word < 8; ++word)
			write_image(image, desc.signature_offset + word * 4u, signature[word]);
		write_image(image, desc.prologue_offset, 0x7c0802a6u);
	}
}

static unsigned checks;
static unsigned failures;

static void check(bool condition, const char *label)
{
	++checks;
	if (!condition) {
		++failures;
		fprintf(stderr, "FAIL: %s\n", label);
	}
}

int main()
{
	Image image;
	image.base = 0x11800000u;
	populate(&image);
	check(ns_rage128ps_producer_verify_base(read_image, &image, image.base),
	      "all exact signatures and prologues identify the image");

	for (unsigned site = 0; site < NS_RAGE128PS_PRODUCER_SITE_COUNT; ++site) {
		uint32_t base = 0;
		unsigned found_site = NS_RAGE128PS_PRODUCER_SITE_COUNT;
		const uint32_t candidate = image.base +
		    ns_rage128ps_producer_site_desc(site).opcode_offset;
		check(ns_rage128ps_producer_identify_candidate(read_image, &image,
		                                                candidate, &base,
		                                                &found_site) &&
		          base == image.base && found_site == site,
		      "each exact opcode candidate derives the same module base");
	}

	for (unsigned site = 0; site < NS_RAGE128PS_PRODUCER_SITE_COUNT; ++site) {
		const NsRage128PsProducerSiteDesc &desc =
		    ns_rage128ps_producer_site_desc(site);
		for (unsigned word = 0; word < 8; ++word) {
			const uint32_t offset = desc.signature_offset + word * 4u;
			image.words[offset / 4u] ^= 1u;
			check(!ns_rage128ps_producer_verify_base(read_image, &image, image.base),
			      "every signature word is mandatory");
			image.words[offset / 4u] ^= 1u;
		}
		image.words[desc.prologue_offset / 4u] ^= 1u;
		check(!ns_rage128ps_producer_verify_base(read_image, &image, image.base),
		      "every producer prologue is mandatory");
		image.words[desc.prologue_offset / 4u] ^= 1u;
	}

	uint32_t ignored_base = 0;
	unsigned ignored_site = 0;
	check(!ns_rage128ps_producer_identify_candidate(read_image, &image, 4u,
	                                                &ignored_base, &ignored_site),
	      "candidate subtraction cannot underflow");
	check(ns_rage128ps_producer_block_has_target(image.base,
	                                            image.base + 0x2c18u, 2u),
	      "a block containing a producer pre-PC is routed to the observer");
	check(!ns_rage128ps_producer_block_has_target(image.base,
	                                             image.base + 0x3000u, 8u),
	      "an unrelated block remains on the JIT path");
	check(ns_rage128ps_bswap32(0xc0289400u) == 0x009428c0u,
	      "stwbrx readback normalization is explicit");
	uint32_t prefix[12];
	check(ns_rage128ps_producer_read_prefix(read_image, &image, image.base,
	                                       prefix, 12u),
	      "a fully backed completion prefix is readable");
	check(!ns_rage128ps_producer_read_prefix(read_image, &image,
	                                        image.base + sizeof(image.words) - 16u,
	                                        prefix, 12u),
	      "a completion prefix crossing the backed image fails closed");

	fprintf(stderr, "Rage128Ps producer trace: %u checks, %u failures\n",
	        checks, failures);
	return failures == 0 ? 0 : 1;
}
