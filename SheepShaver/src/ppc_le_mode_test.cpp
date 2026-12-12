/*
 * ppc_le_mode_test.cpp - unit contract for include/ppc_le_mode.h (MSR[LE] munging).
 *
 * Each check is tied to the PEM (32-bit Programming Environments Manual Rev 2)
 * section 3.1.4 text; see SheepShaver/docs/PPC-LE-MODE.md for URLs.
 *   T1  Table 3-2: XOR 7/6/4/0 for sizes 1/2/4/8; anything else is refused.
 *   T2  Instruction fetch is a word access: PC ^ 4.
 *   T3  Section 3.1.4.2 example: a misaligned word at EA 5 lands on bytes 2, 1, 0, 0x0F.
 *   T4  The per-byte rule and the contiguous in-doubleword rule agree for every
 *       offset and size, and equal Table 3-2 for natural alignment.
 *   T5  The section 3.1.4 struct example: storing struct s through the munged model
 *       gives the true little-endian image with every aligned doubleword
 *       byte-reversed, and every member reads back.
 *   T6  NS_PPC_LE_MODEL spellings.
 */
#include "include/ppc_le_mode.h"

#include <stdio.h>
#include <stdlib.h>

static int n_pass = 0;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); exit(1); } ++n_pass; } while (0)

/* A "physical" big-endian memory and the processor's LE-mode view of it. */
static unsigned char phys[64];

/* Store `size` bytes of `value` as an LE-mode program would (value's least
 * significant byte at EA), using the per-byte rule. */
static void le_store_bytewise(uint32_t ea, unsigned size, uint64_t value)
{
	for (unsigned i = 0; i < size; ++i)
		phys[ppc_le::byte_ea(ea + i)] = (unsigned char)(value >> (8 * i));
}

/* The same store through the contiguous rule: one big-endian access. */
static void le_store_contiguous(uint32_t ea, unsigned size, uint64_t value)
{
	const uint32_t at = ppc_le::contiguous_ea(ea, size);
	for (unsigned i = 0; i < size; ++i)
		phys[at + i] = (unsigned char)(value >> (8 * (size - 1 - i)));
}

static uint64_t le_load_contiguous(uint32_t ea, unsigned size)
{
	const uint32_t at = ppc_le::contiguous_ea(ea, size);
	uint64_t v = 0;
	for (unsigned i = 0; i < size; ++i)
		v = (v << 8) | phys[at + i];
	return v;
}

int main()
{
	/* T1 */
	CHECK(ppc_le::xor_for_size(1) == 7u);
	CHECK(ppc_le::xor_for_size(2) == 6u);
	CHECK(ppc_le::xor_for_size(4) == 4u);
	CHECK(ppc_le::xor_for_size(8) == 0u);
	CHECK(ppc_le::xor_for_size(3) == 0xffffffffu);
	CHECK(ppc_le::xor_for_size(16) == 0xffffffffu);
	CHECK(!ppc_le::size_valid(0) && !ppc_le::size_valid(3) && !ppc_le::size_valid(16));
	CHECK(ppc_le::munge_aligned(0x1000u, 1) == 0x1007u);
	CHECK(ppc_le::munge_aligned(0x1006u, 2) == 0x1000u);
	CHECK(ppc_le::munge_aligned(0x1004u, 4) == 0x1000u);
	CHECK(ppc_le::munge_aligned(0x1008u, 8) == 0x1008u);
	/* The XOR never leaves the page (translation is unchanged). */
	for (uint32_t ea = 0xff8u; ea < 0x1008u; ++ea)
		for (unsigned sz = 1; sz <= 8; sz *= 2)
			if ((ea & (sz - 1)) == 0)
				CHECK((ppc_le::munge_aligned(ea, sz) >> 12) == (ea >> 12));

	/* T2 */
	CHECK(ppc_le::fetch_ea(0xee001b50u) == 0xee001b54u);
	CHECK(ppc_le::fetch_ea(0xee001b54u) == 0xee001b50u);

	/* T3: PEM 3.1.4.2's misaligned word at 5. */
	CHECK(ppc_le::byte_ea(5) == 2u && ppc_le::byte_ea(6) == 1u &&
	      ppc_le::byte_ea(7) == 0u && ppc_le::byte_ea(8) == 0x0fu);
	CHECK(!ppc_le::within_doubleword(5, 4));
	CHECK(ppc_le::within_doubleword(4, 4) && ppc_le::within_doubleword(1, 4));

	/* T4 */
	for (unsigned sz = 1; sz <= 8; sz *= 2) {
		for (uint32_t off = 0; off < 8; ++off) {
			if (!ppc_le::within_doubleword(off, sz))
				continue;
			const uint64_t v = 0x0102030405060708ull >> (8 * (8 - sz));
			memset(phys, 0, sizeof(phys));
			le_store_bytewise(16 + off, sz, v);
			unsigned char a[64];
			memcpy(a, phys, sizeof(a));
			memset(phys, 0, sizeof(phys));
			le_store_contiguous(16 + off, sz, v);
			CHECK(memcmp(a, phys, sizeof(a)) == 0);
			CHECK(le_load_contiguous(16 + off, sz) == v);
			if ((off & (sz - 1)) == 0)
				CHECK(ppc_le::contiguous_ea(16 + off, sz) ==
				      ppc_le::munge_aligned(16 + off, sz));
		}
	}

	/* T5: PEM section 3.1.4 struct s:
	 *   int a = 0x1112_1314; double b = 0x2122_2324_2526_2728;
	 *   char *c = 0x3132_3334; char d[7] = "ABCDEFG"; short e = 0x5152;
	 *   int f = 0x6162_6364;
	 * laid out at offsets a 0, (pad), b 8, c 0x10, d 0x14, (pad), e 0x1c, f 0x20. */
	struct Member { uint32_t off; unsigned size; uint64_t value; };
	const Member members[] = {
		{0x00, 4, 0x11121314u}, {0x08, 8, 0x2122232425262728ull},
		{0x10, 4, 0x31323334u},
		{0x14, 1, 'A'}, {0x15, 1, 'B'}, {0x16, 1, 'C'}, {0x17, 1, 'D'},
		{0x18, 1, 'E'}, {0x19, 1, 'F'}, {0x1a, 1, 'G'},
		{0x1c, 2, 0x5152u}, {0x20, 4, 0x61626364u},
	};
	unsigned char true_le[40] = {};
	memset(phys, 0, sizeof(phys));
	for (const Member &m : members) {
		for (unsigned i = 0; i < m.size; ++i)
			true_le[m.off + i] = (unsigned char)(m.value >> (8 * i));
		CHECK(ppc_le::size_valid(m.size));
		le_store_contiguous(m.off, m.size, m.value);
	}
	for (unsigned dw = 0; dw < 40; dw += 8)
		for (unsigned i = 0; i < 8; ++i)
			CHECK(phys[dw + i] == true_le[dw + 7 - i]);
	/* Spot values of the munged image implied by the rule: a sits in bytes 4..7 as
	 * 11 12 13 14, and d's 'A' is the last byte of doubleword 2 (0x17). */
	CHECK(phys[4] == 0x11 && phys[5] == 0x12 && phys[6] == 0x13 && phys[7] == 0x14);
	CHECK(phys[0x13] == 'A' && phys[0x10] == 'D');
	for (const Member &m : members)
		CHECK(le_load_contiguous(m.off, m.size) == m.value);

	/* T6 */
	CHECK(ppc_le::parse_model(NULL, 0x000c0000) == ppc_le::Model::Munge);
	CHECK(ppc_le::parse_model("", 0x000c1234) == ppc_le::Model::Munge);
	CHECK(ppc_le::parse_model(NULL, 0x00080000) == ppc_le::Model::Stop);
	CHECK(ppc_le::parse_model("munge", 0x00080000) == ppc_le::Model::Munge);
	CHECK(ppc_le::parse_model(NULL, 0) == ppc_le::Model::Stop);
	CHECK(ppc_le::parse_model("", 0x00080000) == ppc_le::Model::Stop);
	CHECK(ppc_le::parse_model("stop", 0x000c0000) == ppc_le::Model::Stop);
	CHECK(ppc_le::parse_model("munge", 0x000c0000) == ppc_le::Model::Munge);
	CHECK(ppc_le::parse_model("byteswap", 0x000c0000) == ppc_le::Model::Invalid);
	CHECK(ppc_le::parse_model("Munge", 0x000c0000) == ppc_le::Model::Invalid);
	CHECK(ppc_le::parse_model("1", 0x000c0000) == ppc_le::Model::Invalid);

	printf("ppc_le_mode_test: PASS (%d checks)\n", n_pass);
	return 0;
}
