#include <cstdio>
#include <vector>

#include "audio_dispatch_locator.h"

static void put_be32(std::vector<uint8_t> &data, size_t offset, uint32_t word)
{
	data[offset + 0] = uint8_t(word >> 24);
	data[offset + 1] = uint8_t(word >> 16);
	data[offset + 2] = uint8_t(word >> 8);
	data[offset + 3] = uint8_t(word);
}

static void put_candidate(std::vector<uint8_t> &data, size_t offset, uint16_t frame = 0xffc0)
{
	put_be32(data, offset + 0x00, 0x7c0802a6);
	put_be32(data, offset + 0x04, 0x90010008);
	put_be32(data, offset + 0x08, 0x94210000u | frame);
	put_be32(data, offset + 0x0c, 0x7c691b78);
	put_be32(data, offset + 0x10, 0xa9090002);
	put_be32(data, offset + 0x14, 0x2c080003);
	put_be32(data, offset + 0xbc, 0x2c080108);
	put_be32(data, offset + 0xc0, 0x418201d4);
}

static bool expect_match(const char *name, std::vector<uint8_t> data, bool expected, uint32_t expected_offset = 0)
{
	uint32_t offset = 0xfeedface;
	const bool matched = newsheep::find_native_audio_dispatcher(data.data(), data.size(), &offset);
	if (matched != expected || (matched && offset != expected_offset)) {
		std::fprintf(stderr, "FAIL %s: matched=%d offset=0x%x\n", name, matched, offset);
		return false;
	}
	return true;
}

int main()
{
	bool ok = true;
	std::vector<uint8_t> data(0x500, 0);

	// Relocation and a different stack allocation are deliberately compatible:
	// neither changes the ComponentParameters or selector contracts we intercept.
	put_candidate(data, 0x180, 0xffb0);
	ok &= expect_match("relocated dispatcher", data, true, 0x180);

	data.assign(0x500, 0);
	put_be32(data, 0x100, 0x7c0802a6);
	put_be32(data, 0x104, 0x90010008);
	ok &= expect_match("common prologue is insufficient", data, false);

	data.assign(0x500, 0);
	put_candidate(data, 0x100);
	put_be32(data, 0x1bc, 0x2c080107);
	ok &= expect_match("missing PlaySourceBuffer case", data, false);

	data.assign(0x700, 0);
	put_candidate(data, 0x100);
	put_candidate(data, 0x400);
	ok &= expect_match("ambiguous candidates fail closed", data, false);

	data.assign(0x500, 0);
	put_candidate(data, 0x102);
	ok &= expect_match("unaligned code is not patched", data, false);

	if (!ok)
		return 1;
	std::puts("audio dispatch locator: PASS");
	return 0;
}
