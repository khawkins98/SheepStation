#include "rom_compat_plan.hpp"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include <string>
#include <type_traits>
#include <vector>

static_assert(!std::is_constructible<RomCompatRuntimeManifest,
	uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t,
	uint32_t>::value,
	"callers must not forge a complete runtime manifest");
static_assert(!std::is_constructible<RomCompatPrivateImageResult,
	std::vector<uint8_t>, std::vector<RomCompatError>, size_t,
	RomCompatRuntimeManifest>::value,
	"callers must not forge a committed private result");
static_assert(!std::is_constructible<RomCompatRuntimeManifest,
	RomCompatRuntimePublicationValidation>::value,
	"untrusted publication validation must not mint a complete manifest");

static int checks = 0;
#define CHECK(condition) do { \
	if (!(condition)) { \
		fprintf(stderr, "FAIL: %s (line %d)\n", #condition, __LINE__); \
		abort(); \
	} \
	++checks; \
} while (0)

/* The production postimage is intentionally pinned word-for-word. */
static const uint32_t expected_legacy_stub[] = {
	0x7c0802a6, 0x90010910, 0x3d000000, 0x6108ffff,
	0x91010920, 0x39200002, 0x91210924, 0x91010928,
	0x39200200, 0x9121092c, 0x91010930, 0x91210934,
	0x39010920, 0x91010080, 0x39210930, 0x91210088,
	0x91210090, 0x91210098, 0x912100a0, 0x912100a8,
	0x912100b0, 0x912100b8, 0x912100c0, 0x912100c8,
	0x912100d0, 0x912100d8, 0x912100e0, 0x912100e8,
	0x912100f0, 0x912100f8, 0x48011d41, 0x80010910,
	0x7c0803a6, 0x4e800020
};

static void put_be32(std::vector<uint8_t> &rom, uint32_t offset, uint32_t value)
{
	rom[offset] = (uint8_t)(value >> 24);
	rom[offset + 1] = (uint8_t)(value >> 16);
	rom[offset + 2] = (uint8_t)(value >> 8);
	rom[offset + 3] = (uint8_t)value;
}

static void put_be16(std::vector<uint8_t> &bytes, uint32_t offset, uint16_t value)
{
	bytes[offset] = (uint8_t)(value >> 8);
	bytes[offset + 1] = (uint8_t)value;
}

static void put_words(std::vector<uint8_t> &rom, uint32_t offset,
	                  const uint32_t *words, size_t count)
{
	for (size_t i = 0; i < count; ++i)
		put_be32(rom, offset + (uint32_t)i * 4, words[i]);
}

static void put_bytes(std::vector<uint8_t> &rom, uint32_t offset,
	                  const uint8_t *bytes, size_t count)
{
	memcpy(&rom[offset], bytes, count);
}

static void check_legacy_paravirtual_riser_space(void)
{
	std::vector<uint8_t> rom(0x320000, 0);
	uint32_t offset = 0;
	CHECK(rom_compat_resolve_legacy_paravirtual_riser_space(
		&rom[0], rom.size(), true, 0x1c, &offset));
	CHECK(offset == 0x318000);
	CHECK(!rom_compat_resolve_legacy_paravirtual_riser_space(
		&rom[0], rom.size(), false, 0x1c, &offset));
	rom[0x31800c] = 1;
	CHECK(!rom_compat_resolve_legacy_paravirtual_riser_space(
		&rom[0], rom.size(), true, 0x1c, &offset));
	CHECK(!rom_compat_resolve_legacy_paravirtual_riser_space(
		&rom[0], 0x318010, true, 0x1c, &offset));
}

static std::vector<uint8_t> trampoline_elf(uint32_t data_filesz = 0x6bc0)
{
	const uint32_t exec_off = 0x100;
	const uint32_t data_off = 0x10400;
	std::vector<uint8_t> elf(data_off + data_filesz, 0);
	elf[0] = 0x7f; elf[1] = 'E'; elf[2] = 'L'; elf[3] = 'F';
	elf[4] = 1; elf[5] = 2;
	put_be16(elf, 16, 2);
	put_be16(elf, 18, 20);
	put_be32(elf, 24, 0x20f078);
	put_be32(elf, 28, 52);
	put_be16(elf, 40, 52);
	put_be16(elf, 42, 32);
	put_be16(elf, 44, 3);

	put_be32(elf, 52 + 0, 1);
	put_be32(elf, 52 + 4, exec_off);
	put_be32(elf, 52 + 8, 0x200000);
	put_be32(elf, 52 + 12, 0x200000);
	put_be32(elf, 52 + 16, 0x10260);
	put_be32(elf, 52 + 20, 0x10260);
	put_be32(elf, 52 + 24, 5);
	put_be32(elf, 52 + 28, 0x1000);

	put_be32(elf, 84 + 0, 1);
	put_be32(elf, 84 + 4, data_off);
	put_be32(elf, 84 + 8, 0x100000);
	put_be32(elf, 84 + 12, 0x100000);
	put_be32(elf, 84 + 16, data_filesz);
	put_be32(elf, 84 + 20, data_filesz == 0x6c08 ? 0x19968 : 0x19920);
	put_be32(elf, 84 + 24, 6);
	put_be32(elf, 84 + 28, 0x1000);
	put_be32(elf, data_off + 0x1e4,
	         data_filesz == 0x6c08 ? 0x00107078 : 0x00107030);

	const uint32_t entry = exec_off + 0xf078;
	put_be32(elf, entry + 0, 0x7d6802a6);
	put_be32(elf, entry + 4, 0x48000009);
	put_be32(elf, entry + 8, 0x001001e8);
	put_be32(elf, entry + 12, 0x7c4802a6);
	put_be32(elf, entry + 16, 0x80420000);
	put_be32(elf, entry + 20, 0x8022fffc);
	return elf;
}

static std::vector<uint8_t> trampoline_elf_v0213(void)
{
	const uint32_t exec_off = 0x100;
	const uint32_t exec_filesz = 0xcd78;
	const uint32_t data_off = 0xcf00;
	const uint32_t data_filesz = 0x5438;
	std::vector<uint8_t> elf(data_off + data_filesz, 0);
	elf[0] = 0x7f; elf[1] = 'E'; elf[2] = 'L'; elf[3] = 'F';
	elf[4] = 1; elf[5] = 2;
	put_be16(elf, 16, 2);
	put_be16(elf, 18, 20);
	put_be32(elf, 24, 0x20bd38);
	put_be32(elf, 28, 52);
	put_be16(elf, 40, 52);
	put_be16(elf, 42, 32);
	put_be16(elf, 44, 3);

	put_be32(elf, 52 + 0, 1);
	put_be32(elf, 52 + 4, exec_off);
	put_be32(elf, 52 + 8, 0x200000);
	put_be32(elf, 52 + 12, 0x200000);
	put_be32(elf, 52 + 16, exec_filesz);
	put_be32(elf, 52 + 20, exec_filesz);
	put_be32(elf, 52 + 24, 5);
	put_be32(elf, 52 + 28, 0x1000);

	put_be32(elf, 84 + 0, 1);
	put_be32(elf, 84 + 4, data_off);
	put_be32(elf, 84 + 8, 0x100000);
	put_be32(elf, 84 + 12, 0x100000);
	put_be32(elf, 84 + 16, data_filesz);
	put_be32(elf, 84 + 20, 0x164e8);
	put_be32(elf, 84 + 24, 6);
	put_be32(elf, 84 + 28, 0x1000);
	put_be32(elf, data_off + 0x190, 0x00105448);

	const uint32_t entry = exec_off + 0xbd38;
	put_be32(elf, entry + 0, 0x7d6802a6);
	put_be32(elf, entry + 4, 0x48000009);
	put_be32(elf, entry + 8, 0x00100194);
	put_be32(elf, entry + 12, 0x7c4802a6);
	put_be32(elf, entry + 16, 0x80420000);
	put_be32(elf, entry + 20, 0x8022fffc);
	return elf;
}

static uint32_t make_bl(uint32_t from, uint32_t to)
{
	uint32_t word = 0;
	CHECK(rom_compat_make_bl(from, to, &word));
	return word;
}

static uint32_t make_b_word(uint32_t from, uint32_t to)
{
	uint32_t word = 0;
	CHECK(rom_compat_make_b(from, to, &word));
	return word;
}

static void add_nanokernel_fixture(std::vector<uint8_t> &rom, bool v0224)
{
	const uint32_t virt = v0224 ? 0x314440 : 0x314420;
	const uint32_t ppc_mode = v0224 ? 0x3143e4 : 0x3143c4;
	const uint32_t save = v0224 ? 0x313eec : 0x313ecc;
	const uint32_t restore = v0224 ? 0x313e38 : 0x313e18;
	const uint32_t restore_trap_caller = v0224 ? 0x313c78 : 0x313c58;
	const uint32_t restore_trap_sibling = v0224 ? 0x313cbc : 0x313c9c;
	const uint32_t trap_tail = v0224 ? 0x32362c : 0x3244d8;
	const uint32_t irq = v0224 ? 0x324658 : 0x325518;
	const uint32_t fe0a_0a = v0224 ? 0x3180ec : 0x318d00;
	const uint32_t fe0a_11 = v0224 ? 0x318654 : 0x319268;
	const uint32_t fe0a_body = v0224 ? 0x318de8 : 0x3199fc;
	const uint32_t page_lookup = v0224 ? 0x318df8 : 0x319a0c;
	const uint32_t kernel_write = v0224 ? 0x31881c : 0x319430;

	const uint32_t virt_words[] = {
		0x7d1b4378, 0x3ba10320, v0224 ? 0x48001051u : 0x48001091u,
		0x5517053e, 0x418200c4};
	put_words(rom, virt, virt_words, 5);
	const uint32_t ppc_words[] = {0x39010420, 0x7d1343a6};
	put_words(rom, ppc_mode, ppc_words, 2);

	const uint32_t save_words[] = {
		0x7d0000a6, 0x61082000, 0x7d000124, 0x4c00012c, 0x556b04e2};
	put_words(rom, save, save_words, 5);
	const uint32_t save_caller_words[] = {
		0x93a601ec, 0x93c601f4, 0x93e601fc,
		v0224 ? 0x40821319u : 0x408212f9u};
	put_words(rom, 0x312bc8, save_caller_words, 4);
	const uint32_t restore_caller_words[] = {
		0x810600f4, 0x814600fc, 0x7d0903a6,
		v0224 ? 0x4082121du : 0x408211fdu};
	put_words(rom, 0x312c18, restore_caller_words, 4);
	const uint32_t m68k_words[] = {0x81210658, 0x39010360, 0x7d1343a6};
	put_words(rom, 0x312afc, m68k_words, 3);
	const uint32_t restore_words[] = {
		0x556804a5, 0x4c820020, 0x810600e4, 0x55080801, 0x7d0000a6,
		0x61082000, 0x4d820020, 0x7d000124, 0x4c00012c};
	put_words(rom, restore, restore_words, 9);
	const uint32_t restore_trap_caller_words[] = {
		0x8186008c, 0x80660094, 0x8086009c, 0x408201b5};
	put_words(rom, restore_trap_caller, restore_trap_caller_words, 4);
	const uint32_t restore_trap_sibling_words[] = {
		0x8186008c, 0x80660094, 0x8086009c, 0x408a0020};
	put_words(rom, restore_trap_sibling, restore_trap_sibling_words, 4);

	static const uint8_t trap_tail_bytes[] = {
		0x7d,0x5a,0x03,0xa6, 0x7d,0x7b,0x03,0xa6,
		0x55,0x08,0x06,0xf7, 0x41,0x82,0x00,0x14,
		0x7d,0x01,0x02,0xa6, 0x55,0x08,0x05,0xea,
		0x50,0xe8,0x9d,0xee, 0x7d,0x01,0x03,0xa6,
		0x7d,0xaf,0xf1,0x20, 0x81,0x46,0x01,0x54,
		0x81,0x66,0x01,0x5c, 0x81,0x86,0x01,0x64,
		0x81,0xa6,0x01,0x6c, 0x80,0xe6,0x01,0x3c,
		0x81,0x06,0x01,0x44, 0x81,0x26,0x01,0x4c,
		0x80,0x06,0x01,0x04, 0x80,0xc1,0x00,0x18,
		0x80,0x21,0x00,0x04, 0x4c,0x00,0x00,0x64};
	put_bytes(rom, trap_tail, trap_tail_bytes, sizeof(trap_tail_bytes));
	const uint32_t riser_words_v24[] = {
		0x4800d851, 0x48000009, 0x5e6e0000, 0x7d0802a6,
		0x4800d511, 0x4800ab29, 0x4bfffb84};
	const uint32_t riser_words_v27[] = {
		0x7f80b80e, 0x4bffe59c, 0x7fa0b80e, 0x4bffe594,
		0x7fc0b80e, 0x4bffe58c, 0x7fe0b80e};
	put_words(rom, 0x318000, v0224 ? riser_words_v24 : riser_words_v27, 7);
	const uint32_t filler_begin = v0224 ? 0x315604 : 0x315624;
	const uint32_t filler_end = 0x315800;
	put_be32(rom, filler_begin - 4,
	         make_b_word(filler_begin - 4, filler_end));
	for (uint32_t offset = filler_begin; offset < filler_end; offset += 4)
		put_be32(rom, offset, 0x60000000);
	const uint32_t irq_words[] = {
		0x54e80295, 0x41820110, 0xb3970000,
		0x7dadfb78, 0x419d0008, 0x7dade838};
	put_words(rom, irq, irq_words, 6);

	const uint32_t fe0a_body_words[] = {0x7e044840, 0x81e106b0, 0x5488103a};
	put_words(rom, fe0a_body, fe0a_body_words, 3);
	rom[fe0a_body + 12] = 0x40;
	rom[fe0a_body + 13] = 0x90;
	put_be32(rom, fe0a_0a - 8, 0x48000d05);
	put_be32(rom, fe0a_0a - 4, v0224 ? 0x409ffaa8 : 0x409ffab4);
	static const uint8_t fe0a_0a_marker[] = {0x55,0x23,0xa3,0x3e,0x4b};
	put_bytes(rom, fe0a_0a, fe0a_0a_marker, sizeof(fe0a_0a_marker));
	put_be32(rom, fe0a_0a + 4, v0224 ? 0x4bfffab8 : 0x4bfffac4);
	put_be32(rom, fe0a_11 - 4, 0x48000799);
	static const uint8_t fe0a_11_marker[] = {
		0x56,0x07,0x06,0x74, 0x2c,0x07,0x00,0x60, 0x40};
	put_bytes(rom, fe0a_11, fe0a_11_marker, sizeof(fe0a_11_marker));
	put_be32(rom, fe0a_11 + 8, v0224 ? 0x409ff534 : 0x409ff540);
	put_be32(rom, page_lookup - 12, 0x81e106b0);
	static const uint8_t page_lookup_pattern[] = {
		0x7e,0x0f,0x40,0x6e, 0x81,0xc1,0x06,0xa4, 0x7e,0x00,0x71,0x20};
	put_bytes(rom, page_lookup, page_lookup_pattern, sizeof(page_lookup_pattern));
	static const uint8_t kernel_write_pattern[] = {
		0x38,0xe0,0x00,0x01, 0x7e,0x10,0x38,0x78, 0x92,0x0f,0x00,0x00};
	put_bytes(rom, kernel_write, kernel_write_pattern, sizeof(kernel_write_pattern));

	/* patch_nanokernel_boot() parcels/NewWorld schema (Slice 4). */
	const uint32_t config_head[] = {
		0x5fffe000, 0x68ffe000, 0x68fff000, 0x68080000, 0x68060000};
	put_words(rom, 0x30d09c, config_head, 5);
	put_be32(rom, 0x30d360, 0xffffffff);
	put_be32(rom, 0x30dfd8, 0);
	const uint32_t boot_entry[] = {
		0x4800000c, v0224 ? 0x0224000cu : 0x0227000cu,
		0x04000000, 0x4ed6b182};
	put_words(rom, 0x310000, boot_entry, 4);
	const uint32_t sr_body[] = {
		0x354afffc, 0x7d86502e, 0x7d8b512e, 0x4181fff4,
		0x90610630, 0x81210630, 0xa1090378, 0x28080101};
	put_words(rom, 0x3106f8, sr_body, 8);
	const uint32_t pvr_primary[] = {
		0x7d9f42a6, 0x558c001d, 0x40820020,
		0x7c1503a6, 0x7c1403a6, 0x7c1183a6,
		0x7c1383a6, 0x7c1583a6, 0x7c1783a6};
	put_words(rom, 0x3104f8, pvr_primary, 9);
	put_be32(rom, 0x310a04, 0x7d9f42a6);

	const uint32_t cpu_chain[] = {0x2c0c0001, 0x396b120c, 0x4182092c};
	put_words(rom, 0x310a1c, cpu_chain, 3);
	const uint32_t sprg3_mq[] = {
		0x7d1343a6, 0x3d000004, 0x7d0003a6, 0x39000000, 0x7d0002a6};
	put_words(rom, 0x3113b8, sprg3_mq, 5);
	const uint32_t msr_words[] = {
		0x7dc000a6, 0x55ce01ca, 0x71ce0040, 0x61cf1012};
	put_words(rom, 0x311400, msr_words, 4);
	const uint32_t sprg_secondary[] = {0x39210360, 0x7d3343a6, 0x39010420};
	put_words(rom, 0x311548, sprg_secondary, 3);
	const uint32_t pvr2_words[] = {0x7eff42a6, 0x56f7843e};
	put_words(rom, 0x311824, pvr2_words, 2);
	put_words(rom, 0x311854, pvr2_words, 2);
	put_words(rom, 0x311894, pvr2_words, 2);
	const uint32_t pvr4_words[] = {0x7d3f42a6, 0x5529843e};
	put_words(rom, v0224 ? 0x317a50 : 0x318670, pvr4_words, 2);

	const uint32_t sdr1_words[] = {0x7d1902a6, 0x551681de, 0x5508001e};
	put_words(rom, 0x311fd4, sdr1_words, 3);
	const uint32_t pgtb_words[] = {
		0x36d6fffc, 0x7ee8b12e, 0x4181fff8,
		v0224 ? 0x480035c1u : 0x480035e1u};
	put_words(rom, 0x311ff4, pgtb_words, 4);
	const uint32_t desc_words[] = {0x97fd0004, 0x3bff1000, 0x4bffffdc};
	put_words(rom, 0x3121d4, desc_words, 3);
	const uint32_t cap_words[] = {0x7ed5e850, 0x810106b4, 0x5508103a};
	put_words(rom, 0x3123a8, cap_words, 3);

	const uint32_t sr_load2[] = {
		0x83a105e8, 0x577c3e78, 0x7fbde02e, 0x577ca43e,
		0xa3dd0000, 0x48000008, 0xa7dd0008, 0xa3fd0002};
	put_words(rom, v0224 ? 0x314da0 : 0x314dc0, sr_load2, 8);

	const uint32_t pm_base = v0224 ? 0x316480 : 0x316890;
	const int pm_sprs[] = {952, 953, 954, 955, 956, 957, 958, 959};
	const uint32_t pm_indices[] = {0, 4, 9, 14, 23, 27, 32, 40};
	for (size_t i = 0; i < 8; ++i) {
		const int spr = pm_sprs[i];
		const uint32_t mtspr = 0x7e4003a6 |
			((uint32_t)(spr & 0x1f) << 16) | ((uint32_t)(spr & 0x3e0) << 6);
		const uint32_t mfspr = 0x7e6002a6 |
			((uint32_t)(spr & 0x1f) << 16) | ((uint32_t)(spr & 0x3e0) << 6);
		put_be32(rom, pm_base + pm_indices[i] * 4, mtspr);
		put_be32(rom, pm_base + (pm_indices[i] + 1) * 4, 0x7e5390f8);
		put_be32(rom, pm_base + (pm_indices[i] + 2) * 4, mfspr);
	}
}

static void add_68k_emul_fixture(std::vector<uint8_t> &rom)
{
	const uint32_t raise_words[] = {
		0x7ca803a6, 0x38c00010, 0x4e800021, 0x60000000,
		0x7ca803a6, 0x38c0002c, 0x4e800021, 0x60000000,
		0x80bf0804, 0x7ca803a6, 0x38c00028, 0x4e800021};
	put_words(rom, 0x36d750, raise_words, 12);
	const uint32_t loop_words[] = {
		0x7c080120, 0x7c0103a6, 0xab780000, 0x537d1b78,
		0x7fa903a6, 0xaf780002, 0x4e800420};
	put_words(rom, 0x36e9d0, loop_words, 7);

	for (uint32_t i = 0; i < 16; ++i)
		put_be32(rom, 0x36e8c0 + i * 4,
		         0x0fff0000u + i - (i == 14 ? 1u : 0u));

	for (uint32_t i = 0; i < 3 + M68K_EMUL_OP_SELECTOR_COUNT; ++i) {
		const uint32_t row = 0x3ff200 + i * 8;
		put_be32(rom, row, 0x80bf0808);
		uint32_t branch = 0;
		assert(rom_compat_make_b(row + 4, 0x36d760, &branch));
		put_be32(rom, row + 4, branch);
	}

	const uint32_t routines[] = {
		0x36f800, 0x36f900, 0x36fa00, 0x36fb00, 0x36fc00, 0x36fd00};
	for (size_t i = 0; i < sizeof(routines) / sizeof(routines[0]); ++i) {
		const uint32_t words = routines[i] == 0x36f800 ? 5 : 27;
		for (uint32_t j = 0; j < words; ++j)
			put_be32(rom, routines[i] + j * 4, 0x60000000);
	}

	const uint32_t dr_words[] = {
		0x4ca80020, 0x80bf0814, 0x53194dac, 0x7ca803a6,
		0x7f20f120, 0x4d15ab82, 0x7fa903a6, 0x4e800021};
	put_words(rom, 0x377840, dr_words, 8);
}

static void add_patch68k_fixture(std::vector<uint8_t> &rom, bool v0224)
{
	static const uint8_t reset[] = {0x4e,0x70};
	put_bytes(rom, 0xba, reset, sizeof(reset));
	static const uint8_t run_alt[] = {0x74,0x00,0x2f,0x0e};
	put_be16(rom, 0xdc, 0x2c57);
	put_bytes(rom, 0xde, run_alt, sizeof(run_alt));

	const uint32_t univ_sig = v0224 ? 0xe0c8 : 0xe198;
	put_be32(rom, univ_sig, 0x3fff0400);
	static const uint8_t via1[] = {0x08,0x00,0x00,0x02,0x67,0x00,0x00,0x2c,0x24,0x68,0x00,0x08};
	static const uint8_t via2[] = {0x24,0x68,0x00,0x08,0x00,0x12,0x00,0x30,0x4e,0x71};
	static const uint8_t via3[] = {0x22,0x68,0x00,0x08,0x28,0x3c,0x20,0x00,0x01,0x00};
	put_bytes(rom, v0224 ? 0xaa08 : 0xaad8, via1, sizeof(via1));
	put_bytes(rom, v0224 ? 0x94c4 : 0x9584, via2, sizeof(via2));
	put_bytes(rom, v0224 ? 0x9570 : 0x9630, via3, sizeof(via3));

	static const uint8_t nvram1[] = {0x48,0xe7,0x01,0x0e,0x24,0x68,0x00,0x08,0x08,0x83,0x00,0x1f};
	put_bytes(rom, v0224 ? 0x7510 : 0x75d0, nvram1, sizeof(nvram1));
	static const uint8_t mem_top[] = {0x2c,0x6c,0xff,0xec,0x2a,0x4c,0xdb,0xec,0xff,0xf4};
	put_bytes(rom, 0x12c, mem_top, sizeof(mem_top));
	static const uint8_t scc[] = {0x21,0xce,0x01,0x08,0x22,0x78,0x0d,0xd8};
	put_bytes(rom, 0x18c, scc, sizeof(scc));

	static const uint8_t ext[] = {0x4e,0x7b,0x00,0x02};
	put_bytes(rom, 0x1b6, ext, sizeof(ext));
	const uint32_t ext1 = v0224 ? 0xa3c4 : 0xa494;
	const uint32_t ext2 = v0224 ? 0xe440 : 0xe510;
	put_be32(rom, 0x1bc, ext1 - 0x1bc);
	put_be32(rom, 0x1c2, ext2 - 0x1c2);
	put_be16(rom, ext1, 0x2f30);
	put_be16(rom, ext2, 0x2078);
	static const uint8_t ext_cache2[] = {0x4f,0xef,0xff,0xec,0x20,0x4f,0x10,0xbc,0x00,0x01,0x11,0x7c,0x00,0x1b};
	put_bytes(rom, v0224 ? 0xe5d6 : 0xe6a6, ext_cache2, sizeof(ext_cache2));

	static const uint8_t jump[] = {0x41,0xfa,0x00,0x0e,0x21,0xc8,0x20,0x10,0x4e,0x75};
	const uint32_t jump_base = v0224 ? 0x5070 : 0x5130;
	const uint32_t jump_end = v0224 ? 0x69c0 : 0x6a80;
	put_bytes(rom, jump_base, jump, sizeof(jump));
	uint32_t cursor = jump_base + 16;
	for (uint32_t group = 0; group < 19; ++group) {
		const uint32_t count = group == 18 ? 81 : 80;
		for (uint32_t i = 0; i < count; ++i) {
			put_be32(rom, cursor, 0xffc00000u | ((group * 80 + i) * 2u));
			cursor += 4;
		}
		if (group != 18) {
			cursor += 4; /* one zero separator */
			put_be32(rom, cursor, 0x41fa000e);
			cursor += 16;
		}
	}
	CHECK(cursor + 20 == jump_end);
	put_be32(rom, jump_end, 1);

	static const uint8_t sys_zone[] = {0x00,0x00,0x28,0x00,0x00,0x00,0x40,0x00};
	put_bytes(rom, 0x6c0, sys_zone, sizeof(sys_zone));
	static const uint8_t boot_stack[] = {0x08,0x38,0x00,0x06,0x24,0x0b};
	put_bytes(rom, 0x5fa, boot_stack, sizeof(boot_stack));
	static const uint8_t cuda[] = {0x08,0xa9,0x00,0x04,0x16,0x00,0x4e,0x71,0x13,0x7c,0x00,0x84,0x1c,0x00,0x4e,0x71};
	static const uint8_t adb[] = {0x08,0x2b,0x00,0x05,0x01,0x5d,0x66,0xf8};
	put_bytes(rom, v0224 ? 0x9b12 : 0x9be2, cuda, sizeof(cuda));
	put_bytes(rom, v0224 ? 0x2b6b0 : 0x2b780, adb, sizeof(adb));
	static const uint8_t tm_task[] = {0x30,0x3c,0x4e,0x2b,0xa9,0xc9};
	put_bytes(rom, 0x262, tm_task, sizeof(tm_task));
	static const uint8_t native_name[] = {0x70,0xff,0xab,0xeb};
	put_bytes(rom, 0x2fa, native_name, sizeof(native_name));

	static const uint8_t scsi[] = {
		0x4e,0x56,0x00,0x00,0x20,0x3c,0x00,0x00,0x04,0x0c,0xa7,0x1e,
		0x21,0xc8,0x0c,0x0c,0x4e,0xba,0xfd,0xee,0x4e,0x5e,0x4e,0x75,
		0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x4e,0x56,0x00,0x00
	};
	static const uint8_t scsi_var[] = {0x70,0x01,0xa0,0x89,0x4a,0x6e,0xfe,0xac,0x4f,0xef,0x00,0x10,0x66,0x00};
	static const uint8_t scsi_var2[] = {0x4e,0x56,0xfc,0x58,0x48,0xe7,0x1f,0x38};
	put_bytes(rom, v0224 ? 0x18d60 : 0x18e30, scsi, sizeof(scsi));
	put_bytes(rom, v0224 ? 0x1914c : 0x1921c, scsi_var, sizeof(scsi_var));
	put_bytes(rom, v0224 ? 0x192f0 : 0x193c0, scsi_var2, sizeof(scsi_var2));
	static const uint8_t init_res[] = {0x4a,0xb8,0x0a,0x50,0x6e,0x20};
	static const uint8_t check_load[] = {0x20,0x78,0x07,0xf0,0x4e,0xd0};
	put_bytes(rom, v0224 ? 0x64f4a : 0x650aa, init_res, sizeof(init_res));
	put_bytes(rom, v0224 ? 0x661c8 : 0x66328, check_load, sizeof(check_load));
	static const uint8_t drvr_install[] = {0xa7,0x1e,0x21,0xc8,0x01,0x1c,0x4e,0x75};
	put_bytes(rom, 0x9bc, drvr_install, sizeof(drvr_install));
	static const uint8_t egret[] = {0x2f,0x30,0x81,0xe2,0x20,0x10,0x00,0x18};
	put_bytes(rom, v0224 ? 0x97ec : 0x98ac, egret, sizeof(egret));
	static const uint8_t shutdown[] = {0x40,0xe7,0x00,0x7c,0x07,0x00,0x48,0xe7,0x3f,0x00,0x2c,0x00,0x2e,0x01};
	const uint32_t shutdown_at = v0224 ? 0x2c69e : 0x2c76e;
	put_be16(rom, shutdown_at - 8, 0x61ff);
	put_bytes(rom, shutdown_at, shutdown, sizeof(shutdown));
	static const uint8_t via_int[] = {0x70,0x7f,0xc0,0x29,0x1a,0x00,0xc0,0x29,0x1c,0x00};
	static const uint8_t via_int2[] = {0x13,0x7c,0x00,0x02,0x1a,0x00,0x4e,0x71,0x52,0xb8,0x01,0x6a};
	static const uint8_t via_int3[] = {0x48,0xe7,0xf0,0xf0,0x76,0x01,0x60,0x26};
	put_bytes(rom, v0224 ? 0xee5c : 0xef2c, via_int, sizeof(via_int));
	put_bytes(rom, v0224 ? 0xbaf8 : 0xbbc8, via_int2, sizeof(via_int2));
	put_bytes(rom, v0224 ? 0xeb80 : 0xec50, via_int3, sizeof(via_int3));

	/* Minimal production-format resource chain: nlib 10, then nsrd 1. */
	const uint32_t resource_head = v0224 ? 0xaa070 : 0xaa2d0;
	const uint32_t rec1 = resource_head + 0x28;
	const uint32_t rec2 = resource_head + 0x48;
	put_be32(rom, 0x1a, resource_head);
	rom[resource_head + 5] = 8;
	put_be32(rom, resource_head, rec1 - 8);
	put_be32(rom, rec1, rec2 - 8);
	put_be32(rom, rec1 + 4, v0224 ? 0x169840 : 0x16a290);
	put_be32(rom, rec1 + 8, rom_compat_fourcc('n','l','i','b'));
	put_be16(rom, rec1 + 12, 10);
	put_be32(rom, rec2, 0);
	put_be32(rom, rec2 + 4, v0224 ? 0xbaa10 : 0xbac70);
	put_be32(rom, rec2 + 8, rom_compat_fourcc('n','s','r','d'));
	put_be16(rom, rec2 + 12, 1);
	static const uint8_t hpchk[] = {0x80,0x80,0x03,0x16,0x94,0x21,0xff,0xb0,0x83,0xc4,0x00,0x04};
	put_bytes(rom, v0224 ? 0x16c114 : 0x16cb64, hpchk, sizeof(hpchk));

	/* Minimal trap-table image for the active/default tail. */
	const uint32_t trap_base = v0224 ? 0xa8c70 : 0xa8ed0;
	put_be32(rom, 0x22, trap_base);
	auto trap_entry = [&](uint16_t trap) -> uint32_t {
		return trap_base + 4 * (trap > 0xa800 ? (trap & 0x3ff) : ((trap & 0xff) + 0x400));
	};
	put_be32(rom, trap_entry(0xa07c), v0224 ? 0x2b32c : 0x2b3fc);
	static const uint8_t adb_op[] = {
		0x48,0xe7,0x10,0x30,0x26,0x78,0x0c,0xf8,0x40,0xe7,0x00,0x7c,
		0x07,0x00,0x22,0x6b,0x01,0x48,0x08,0x2b,0x00,0x02,0x01,0x5d,
		0x66,0x06,0xb3,0xeb,0x01,0x44,0x67,0x2c,0x12,0xc0,0x52,0x49,
		0x22,0xd8,0x22,0xd8,0x22,0xd8,0xb3,0xeb,0x01,0x40,0x65,0x04,
		0x22,0x6b,0x01,0x3c,0x27,0x49
	};
	put_bytes(rom, v0224 ? 0x2b32c : 0x2b3fc, adb_op, sizeof(adb_op));
	put_be32(rom, trap_entry(0xa05b), v0224 ? 0xe508 : 0xe5d8);
	put_be32(rom, trap_entry(0xa9fc), v0224 ? 0x33036 : 0x33106);
	put_be32(rom, trap_entry(0xa9fd), v0224 ? 0x33084 : 0x33154);
	put_be32(rom, trap_entry(0xa9fe), v0224 ? 0x330f4 : 0x331c4);
	const uint32_t idle = v0224 ? 0xbbf0 : 0xbcc0;
	put_be32(rom, trap_entry(0xabf7), idle);
	put_be16(rom, idle, 0x4eba);
	put_be16(rom, idle + 4, 0x70fe);
}

static std::vector<uint8_t> fixture(uint32_t cafpm_target,
	                                int16_t kdp_displacement,
	                                uint32_t adb_completion_offset)
{
	std::vector<uint8_t> rom(0x400000, 0);
	const uint32_t calls[] = {0x3124e4, 0x312568};
	for (size_t i = 0; i < 2; ++i)
		put_be32(rom, calls[i], make_bl(calls[i], cafpm_target));

	static const uint8_t cafpm_identity[] = {
		0x7e,0x08,0x02,0xa6, 0x7e,0x20,0x00,0x26,
		0x92,0x01,0xfd,0x88, 0x92,0x21,0xfd,0x8c, 0x48,0x00,0x00,0x25,
		'C','o','n','v','e','r','t','i','n','g',' ','P','M','D','T','s',' ',
		't','o',' ','a','r','e','a','s','^','n',0
	};
	memcpy(&rom[cafpm_target], cafpm_identity, sizeof(cafpm_identity));

	const uint32_t dispatch = 0x3126cc;
	put_be32(rom, dispatch + 0,  0x80810648);
	put_be32(rom, dispatch + 4,  0x810105a4);
	put_be32(rom, dispatch + 8,  0x81210000 | (uint16_t)kdp_displacement);
	put_be32(rom, dispatch + 12, 0x390826e8);
	put_be32(rom, dispatch + 16, 0x7d1a03a6);
	put_be32(rom, dispatch + 20, 0x7d3b03a6);
	put_be32(rom, dispatch + 24, 0x4c000064);

	static const uint8_t adb_completion[] = {
		0x2f,0x30,0x81,0xe2,0x20,0x10,0x00,0x24,0x4e,0x75
	};
	memcpy(&rom[adb_completion_offset], adb_completion, sizeof(adb_completion));

	for (uint32_t offset = 0x2fd750; offset < 0x2fd780; offset += 4)
		put_be32(rom, offset, 0x6b636b63);
	add_nanokernel_fixture(rom, kdp_displacement == (int16_t)-0x944);
	add_68k_emul_fixture(rom);
	add_patch68k_fixture(rom, kdp_displacement == (int16_t)-0x944);
	return rom;
}

static std::vector<uint8_t> fixture_v0228(void)
{
	std::vector<uint8_t> rom = fixture(0x31f3b8, (int16_t)-0x964, 0x98a2);
	put_be32(rom, 0x310004, 0x0228000c);

	/* v02.28 keeps the later code sites but moves the resource/trap schemas. */
	memset(&rom[0xa8e40], 0, 0x1400);
	const uint32_t trap_base = 0xa8e40;
	put_be32(rom, 0x22, trap_base);
	auto trap_entry = [&](uint16_t trap) -> uint32_t {
		return trap_base + 4 * (trap > 0xa800 ? (trap & 0x3ff) : ((trap & 0xff) + 0x400));
	};
	put_be32(rom, trap_entry(0xa07c), 0x2b3fc);
	put_be32(rom, trap_entry(0xa05b), 0xe5d8);
	put_be32(rom, trap_entry(0xa9fc), 0x33106);
	put_be32(rom, trap_entry(0xa9fd), 0x33154);
	put_be32(rom, trap_entry(0xa9fe), 0x331c4);
	put_be32(rom, trap_entry(0xabf7), 0xbcc0);

	const uint32_t resource_head = 0xaa240;
	const uint32_t rec1 = resource_head + 0x28;
	const uint32_t rec2 = resource_head + 0x48;
	put_be32(rom, 0x1a, resource_head);
	rom[resource_head + 5] = 8;
	put_be32(rom, resource_head, rec1 - 8);
	put_be32(rom, rec1, rec2 - 8);
	put_be32(rom, rec1 + 4, 0x16a290);
	put_be32(rom, rec1 + 8, rom_compat_fourcc('n','l','i','b'));
	put_be16(rom, rec1 + 12, 10);
	put_be32(rom, rec2, 0);
	put_be32(rom, rec2 + 4, 0xbac70);
	put_be32(rom, rec2 + 8, rom_compat_fourcc('n','s','r','d'));
	put_be16(rom, rec2 + 12, 1);

	static const uint8_t hpchk[] = {
		0x80,0x80,0x03,0x16,0x94,0x21,0xff,0xb0,0x83,0xc4,0x00,0x04
	};
	memset(&rom[0x16cb64], 0, sizeof(hpchk));
	put_bytes(rom, 0x16cb44, hpchk, sizeof(hpchk));
	return rom;
}

static std::vector<uint8_t> fixture_v0213_slice1(void)
{
	std::vector<uint8_t> rom(0x400000, 0);
	add_nanokernel_fixture(rom, false);
	add_68k_emul_fixture(rom);
	const uint32_t raise_words[] = {
		0x7ca803a6, 0x38c00010, 0x4e800021, 0x60000000,
		0x7ca803a6, 0x38c0002c, 0x4e800021, 0x60000000,
		0x80bf0804, 0x7ca803a6, 0x38c00028, 0x4e800021};
	put_words(rom, 0x36d740, raise_words, 12);
	const uint32_t loop_words[] = {
		0x7c080120, 0x7c0103a6, 0xab780000, 0x537d1b78,
		0x7fa903a6, 0xaf780002, 0x4e800420};
	put_words(rom, 0x36e9cc, loop_words, 7);
	put_be32(rom, 0x310004, 0x02130009);

	static const uint8_t cafpm_entry[] = {
		0x7e,0x08,0x02,0xa6, 0x7e,0x20,0x00,0x26,
		0x92,0x01,0xfd,0xc8, 0x92,0x21,0xfd,0xcc,
		0x39,0x00,0x00,0x90, 0x48,0x00,0x22,0x89
	};
	put_bytes(rom, 0x31c3c8, cafpm_entry, sizeof(cafpm_entry));
	put_be32(rom, 0x311ba0, make_bl(0x311ba0, 0x31c3c8));
	put_be32(rom, 0x311bf4, make_bl(0x311bf4, 0x31c3c8));

	static const uint8_t caller_anchor[] = {
		0x85,0x13,0x00,0x08, 0x56,0xbf,0x50,0x3e,
		0x63,0xff,0x0c,0x00
	};
	static const uint8_t old_tail[] = {
		0x7d,0x92,0x43,0xa6, 0x7d,0x5a,0x03,0xa6,
		0x7d,0x7b,0x03,0xa6
	};
	put_bytes(rom, 0x311b58, caller_anchor, sizeof(caller_anchor));
	put_bytes(rom, 0x313580, old_tail, sizeof(old_tail));
	put_be32(rom, 0x311bf0, make_b_word(0x311bf0, 0x313580));

	/* Measured v02.13 Slice-3 alternates. */
	memset(&rom[0x314420], 0, 20);
	const uint32_t virt_words[] = {
		0x7d1b4378, 0x3ba10320, 0x48000e65, 0x5517053e, 0x418200bc};
	put_words(rom, 0x313414, virt_words, 5);
	memset(&rom[0x3244d8], 0, 80);
	static const uint8_t trap_tail[] = {
		0x7d,0x5a,0x03,0xa6, 0x7d,0x7b,0x03,0xa6,
		0x7d,0xaf,0xf1,0x20, 0x81,0x46,0x01,0x54,
		0x81,0x66,0x01,0x5c, 0x81,0x86,0x01,0x64,
		0x81,0xa6,0x01,0x6c, 0x80,0xe6,0x01,0x3c,
		0x81,0x06,0x01,0x44, 0x81,0x26,0x01,0x4c,
		0x80,0x06,0x01,0x04, 0x80,0xc1,0x00,0x18,
		0x80,0x21,0x00,0x04, 0x4c,0x00,0x00,0x64};
	put_bytes(rom, 0x31f89c, trap_tail, sizeof(trap_tail));
	const uint32_t riser_words[] = {
		0, 0, 0, 0, 0x7cbbfba6, 0x38600000, 0x4bffa1dc};
	put_words(rom, 0x318000, riser_words, 7);
	memset(&rom[0x315620], 0, 0x1e0); /* Remove the generic v02.27 filler. */
	put_be32(rom, 0x317f20, make_b_word(0x317f20, 0x318000));
	for (uint32_t offset = 0x317f24; offset < 0x318000; offset += 4)
		put_be32(rom, offset, 0x60000000);
	/* v02.13 has no legacy six-word IRQ post leg.  Its native producer stages
	 * the allowed mask in KDP-0x72c and its restore consumer reapplies it after
	 * a context reload. */
	memset(&rom[0x325518], 0, 24);
	const uint32_t irq_producer[] = {
		0x8a7a0018, 0x8221f8d4, 0x82010674, 0x81010678,
		0x7e104038, 0x7e318378, 0x9221f8d4, 0x2c130000};
	put_words(rom, 0x31a8e8, irq_producer, 8);
	const uint32_t irq_capture[] = {
		0x7ceff120, 0x39000000, 0x7f7be078, 0x83a1f8d4,
		0x937e0064, 0x9101f8d4, 0x41880054};
	put_words(rom, 0x31fa3c, irq_capture, 7);
	const uint32_t irq_reapply[] = {
		0x83410674, 0x83c10678, 0x7f5af038, 0x822600cc,
		0x62310100, 0x922600cc, 0x2c1d0000, 0x7dadeb78,
		0x40820014, 0x7f5d6839, 0x4082000c, 0x83a10678,
		0x7dade838};
	put_words(rom, 0x31faa8, irq_reapply, 13);

	memset(&rom[0x318cf8], 0, 20);
	memset(&rom[0x319264], 0, 20);
	memset(&rom[0x3199fc], 0, 40);
	memset(&rom[0x319430], 0, 12);
	const uint32_t fe0a_body_words[] = {0x7e044840, 0x81e106b0, 0x5488103a};
	put_words(rom, 0x317470, fe0a_body_words, 3);
	rom[0x31747c] = 0x40;
	rom[0x31747d] = 0x90;
	put_be32(rom, 0x316b28, 0x48000949);
	put_be32(rom, 0x316b2c, 0x409ffbec);
	static const uint8_t fe0a_0a_marker[] = {0x55,0x23,0xa3,0x3e,0x4b};
	put_bytes(rom, 0x316b30, fe0a_0a_marker, sizeof(fe0a_0a_marker));
	put_be32(rom, 0x316b34, 0x4bfffbf8);
	put_be32(rom, 0x316ebc, 0x480005b5);
	static const uint8_t fe0a_11_marker[] = {
		0x56,0x07,0x06,0x74, 0x2c,0x07,0x00,0x60, 0x40};
	put_bytes(rom, 0x316ec0, fe0a_11_marker, sizeof(fe0a_11_marker));
	put_be32(rom, 0x316ec8, 0x409ff850);
	put_be32(rom, 0x317474, 0x81e106b0);
	static const uint8_t page_lookup[] = {
		0x7e,0x0f,0x40,0x6e, 0x81,0xc1,0x06,0xa4, 0x7e,0x00,0x71,0x20};
	put_bytes(rom, 0x317480, page_lookup, sizeof(page_lookup));
	static const uint8_t kernel_write[] = {
		0x38,0xe0,0x00,0x01, 0x7e,0x10,0x38,0x78, 0x92,0x0f,0x00,0x00};
	put_bytes(rom, 0x316fe8, kernel_write, sizeof(kernel_write));

	/* Measured v02.13 NanoKernel boot alternates. */
	put_be32(rom, 0x30dfd8, 0xffc0002a);
	put_be32(rom, 0x310000, 0x48000008);
	put_be32(rom, 0x310008, 0x4ed6b182);
	memset(&rom[0x3106f8], 0, 32);
	const uint32_t sr_body[] = {
		0x354afffc, 0x7d86502e, 0x7d8b512e, 0x4181fff4};
	put_words(rom, 0x31054c, sr_body, 4);
	memset(&rom[0x3104f8], 0, 36);
	memset(&rom[0x310a1c], 0, 12);
	const uint32_t pvr_primary[] = {
		0x7d9f42a6, 0x91810f60, 0x558c843e,
		0x8161064c, 0x39410f70, 0x39200024,
		0x2c0c0001, 0x396b0f48, 0x418208c0};
	put_words(rom, 0x3107ac, pvr_primary, 9);
	const uint32_t cpu_table[] = {
		0x00001000, 0x00008000, 0x00008000,
		0x00200020, 0x00010040, 0x00400020,
		0x00200020, 0x00080008, 0x01000002};
	put_words(rom, 0x310f48, cpu_table, 9);
	const uint32_t handler[] = {
		0x3529fffc, 0x7d8b482e, 0x7d8a492e, 0x4181fff4};
	put_words(rom, 0x31108c, handler, 4);
	memset(&rom[0x3113b8], 0, 20);
	const uint32_t sprg_mq[] = {
		0x7d1343a6, 0x3d000004, 0x7d0003a6, 0x39000000, 0x7d0002a6};
	put_words(rom, 0x3110c4, sprg_mq, 5);
	put_be32(rom, 0x3110fc, 0x650700a0);
	memset(&rom[0x311400], 0, 16);
	const uint32_t msr[] = {0x7dc000a6, 0x55ce01ca, 0x71ce0040, 0x61cf1012};
	put_words(rom, 0x311108, msr, 4);
	memset(&rom[0x311548], 0, 12);
	const uint32_t sprg_secondary[] = {0x39210360, 0x7d3343a6, 0x39010420};
	put_words(rom, 0x311194, sprg_secondary, 3);
	memset(&rom[0x311824], 0, 8);
	memset(&rom[0x311854], 0, 8);
	memset(&rom[0x311894], 0, 8);
	memset(&rom[0x318670], 0, 8);
	const uint32_t pvr2[] = {0x7eff42a6, 0x56f7843e};
	put_words(rom, 0x31144c, pvr2, 2);
	put_words(rom, 0x311474, pvr2, 2);
	const uint32_t pvr4[] = {0x7d3f42a6, 0x5529843e};
	put_words(rom, 0x316654, pvr4, 2);
	memset(&rom[0x311fd4], 0, 12);
	const uint32_t sdr1[] = {0x7d1902a6, 0x551681de, 0x5508001e};
	put_words(rom, 0x3118d8, sdr1, 3);
	memset(&rom[0x311ff4], 0, 16);
	const uint32_t pgtb[] = {
		0x36d6fffc, 0x7ee8b12e, 0x4181fff8, 0x48002aa5};
	put_words(rom, 0x3118f8, pgtb, 4);
	memset(&rom[0x3121d4], 0, 12);
	const uint32_t desc[] = {0x97fd0004, 0x3bff1000, 0x4bffffdc};
	put_words(rom, 0x311af8, desc, 3);
	const uint32_t cap[] = {
		0x810106b4, 0x7ed5e850, 0x5508103a,
		0x7c164040, 0x3a760004, 0x5673f0be};
	put_words(rom, 0x311b04, cap, 6);
	const uint32_t sr_caller_anchor[] = {0x3ed6ffff, 0x4181ffdc, 0xb2c80002};
	put_words(rom, 0x311b74, sr_caller_anchor, 3);
	static const uint8_t old_sr_load[] = {
		0x7c,0x00,0x04,0xac, 0x83,0x9d,0x00,0x00, 0x93,0x81,0x05,0xe8};
	put_bytes(rom, 0x314048, old_sr_load, sizeof(old_sr_load));
	put_be32(rom, 0x311ba8, make_bl(0x311ba8, 0x314048));
	put_be32(rom, 0x313e4c, make_b_word(0x313e4c, 0x314048));
	put_be32(rom, 0x31ff3c, make_bl(0x31ff3c, 0x314048));
	memset(&rom[0x314dc0], 0, 32);
	const uint32_t sr_load2[] = {
		0x83a105e8, 0x577c3e78, 0x7fbde02e, 0x577ca43e,
		0xa3dd0000, 0x48000008, 0xa7dd0008, 0xa3fd0002};
	put_words(rom, 0x313c1c, sr_load2, 8);
	memset(&rom[0x316890], 0, 66 * 4);
	const int pm_sprs[] = {952, 953, 954, 955, 956, 957, 958, 959};
	const uint32_t pm_indices[] = {0, 4, 9, 14, 23, 27, 32, 40};
	for (size_t i = 0; i < 8; ++i) {
		const int spr = pm_sprs[i];
		const uint32_t mtspr = 0x7e4003a6 |
			((uint32_t)(spr & 0x1f) << 16) | ((uint32_t)(spr & 0x3e0) << 6);
		const uint32_t mfspr = 0x7e6002a6 |
			((uint32_t)(spr & 0x1f) << 16) | ((uint32_t)(spr & 0x3e0) << 6);
		put_be32(rom, 0x315058 + pm_indices[i] * 4, mtspr);
		put_be32(rom, 0x315058 + (pm_indices[i] + 1) * 4, 0x7e5390f8);
		put_be32(rom, 0x315058 + (pm_indices[i] + 2) * 4, mfspr);
	}

	/* Measured v02.13 patch_68k_emul preimages. */
	for (uint32_t i = 0; i < 16; ++i)
		put_be32(rom, 0x36e8c0 + i * 4, 0x0fff0000u + i);
	for (uint32_t i = 0; i < 3 + M68K_EMUL_OP_SELECTOR_COUNT; ++i) {
		const uint32_t row = 0x3ff200 + i * 8;
		put_be32(rom, row + 4, make_b_word(row + 4, 0x36d750));
	}

	static const uint8_t adb_completion[] = {
		0x2f,0x30,0x81,0xe2,0x20,0x10,0x00,0x24,0x4e,0x75
	};
	put_bytes(rom, 0x10b96, adb_completion, sizeof(adb_completion));
	for (uint32_t offset = 0x2fd750; offset < 0x2fd780; offset += 4)
		put_be32(rom, offset, 0x6b636b63);
	return rom;
}

static const RomCompatSite *site_named(const RomCompatibilityPlan &plan,
	                                   const char *name)
{
	for (size_t i = 0; i < plan.sites().size(); ++i) {
		if (plan.sites()[i].name == name)
			return &plan.sites()[i];
	}
	return NULL;
}

static bool has_error(const RomCompatibilityPlan &plan, const char *site,
	                  RomCompatErrorCode code)
{
	for (size_t i = 0; i < plan.errors().size(); ++i) {
		if (plan.errors()[i].site == site && plan.errors()[i].code == code)
			return true;
	}
	return false;
}

static bool has_apply_error(const RomCompatPrivateImageResult &result,
	                        const char *site, RomCompatErrorCode code)
{
	for (size_t i = 0; i < result.errors().size(); ++i) {
		if (result.errors()[i].site == site && result.errors()[i].code == code)
			return true;
	}
	return false;
}

static bool has_manifest_error(const std::vector<RomCompatError> &errors,
	                           RomCompatErrorCode code)
{
	for (size_t i = 0; i < errors.size(); ++i) {
		if (errors[i].site == "runtime-manifest" && errors[i].code == code)
			return true;
	}
	return false;
}

static size_t planned_write_count(const RomCompatibilityPlan &plan)
{
	size_t count = 0;
	for (size_t i = 0; i < plan.sites().size(); ++i)
		count += plan.sites()[i].writes.size();
	return count;
}

static bool plan_covers_decoded_offset(const RomCompatibilityPlan &plan,
	                                   uint32_t offset)
{
	for (size_t i = 0; i < plan.sites().size(); ++i) {
		const RomCompatSite &site = plan.sites()[i];
		if (site.address_space != "decoded-rom")
			continue;
		if (offset >= site.offset &&
		    (uint64_t)offset < (uint64_t)site.offset + site.expected_preimage.size())
			return true;
		for (size_t j = 0; j < site.writes.size(); ++j) {
			if (offset >= site.writes[j].offset &&
			    (uint64_t)offset < (uint64_t)site.writes[j].offset +
			                       site.writes[j].preimage.size())
				return true;
		}
	}
	return false;
}

static RomCompatPrivateImageResult apply_private(
	const RomCompatibilityPlan &plan, const uint8_t *source, size_t source_size,
	const std::vector<uint8_t> &container,
	const RomCompatProfile &profile = RomCompatProfile())
{
	return rom_compat_apply_private_image(
		plan, source, source_size,
		container.empty() ? NULL : &container[0], container.size(), profile);
}

static const char *fact_named(const RomCompatSite *site, const char *name)
{
	if (site == NULL)
		return NULL;
	for (size_t i = 0; i < site->facts.size(); ++i) {
		if (site->facts[i].name == name)
			return site->facts[i].value.c_str();
	}
	return NULL;
}

static const RomCompatWrite *write_at(const RomCompatSite *site, uint32_t offset)
{
	if (site == NULL)
		return NULL;
	for (size_t i = 0; i < site->writes.size(); ++i) {
		if (site->writes[i].offset == offset)
			return &site->writes[i];
	}
	return NULL;
}

static void check_pinned_control(void)
{
	std::vector<uint8_t> rom = fixture(0x31f3b8, (int16_t)-0x964, 0x98a2);
	std::vector<uint8_t> container = trampoline_elf();
	const std::vector<uint8_t> before = rom;
	const std::vector<uint8_t> container_before = container;
	const RomCompatibilityPlan plan = rom_compat_build_stage2_slice2(
		&rom[0], rom.size(), &container[0], container.size());

	CHECK(plan.complete());
	CHECK(plan.sites().size() == plan.required_site_count());
	CHECK(plan.required_site_count() == 18);
	CHECK(strcmp(plan.coverage(), "stage2-slice2") == 0);
	CHECK(rom == before); /* Building a plan must never mutate the decoded ROM. */
	CHECK(container == container_before);

	const RomCompatSite *cafpm1 = site_named(plan, "cafpm-call-1");
	const RomCompatSite *cafpm2 = site_named(plan, "cafpm-call-2");
	const RomCompatSite *dispatch = site_named(plan, "ppc68k-dispatch-tail");
	const RomCompatSite *completion = site_named(plan, "adb-native-completion");
	const RomCompatSite *callback = site_named(plan, "adb-hle-callback-space");
	CHECK(cafpm1 && cafpm1->offset == 0x3124e4);
	CHECK(cafpm2 && cafpm2->offset == 0x312568);
	CHECK(dispatch && dispatch->offset == 0x3126cc);
	CHECK(completion && completion->offset == 0x98a2);
	CHECK(callback && callback->offset == 0x2fd750);
	CHECK(cafpm1->expected_preimage.size() == 4);
	CHECK(rom_compat_be32(&cafpm1->expected_preimage[0]) == 0x4800ced5);
	CHECK(cafpm2->expected_preimage.size() == 4);
	CHECK(rom_compat_be32(&cafpm2->expected_preimage[0]) == 0x4800ce51);
	CHECK(cafpm1->writes.size() == 1);
	CHECK(rom_compat_be32(&cafpm1->writes[0].postimage[0]) == 0x4bffb11d);
	CHECK(cafpm2->writes.size() == 1);
	CHECK(rom_compat_be32(&cafpm2->writes[0].postimage[0]) == 0x4bffb099);
	CHECK(dispatch->writes.size() == 1);
	CHECK(dispatch->writes[0].offset == 0x3126dc);
	CHECK(rom_compat_be32(&dispatch->writes[0].postimage[0]) == 0x7d0903a6);
	CHECK(rom_compat_be32(&dispatch->writes[0].postimage[4]) == 0x4e800420);
	CHECK(rom_compat_be32(&dispatch->writes[0].postimage[8]) == 0x60000000);
	CHECK(completion->writes.empty());
	CHECK(callback->expected_preimage.size() == 0x30);
	CHECK(callback->reservation_size == 0x30);
	CHECK(callback->writes.size() == 1);
	CHECK(callback->writes[0].postimage.size() == 0x2e);
    // Inspect the sealed published code bytes, not a simulated 68k callback.
    const auto &active_code=callback->writes[0].postimage;
    CHECK(active_code[5]==3 && active_code[39]==3 && active_code[40]==0x56);
    RomCompatProfile passive_profile;passive_profile.cuda_active_receive=false;
    CHECK(!rom_compat_profiles_equal(passive_profile,RomCompatProfile()));
    const auto passive_plan=rom_compat_build_stage2_slice2(
        rom.data(),rom.size(),container.data(),container.size(),passive_profile);
    CHECK(passive_plan.complete());
    const auto *passive_callback=site_named(passive_plan,"adb-hle-callback-space");
    CHECK(passive_callback && passive_callback->reservation_size==0x30);
    const auto &passive_code=passive_callback->writes[0].postimage;
    CHECK(passive_code.size()==46 && passive_code[5]==2 && passive_code[39]==2 && passive_code[40]==0x54);
    for(unsigned i=0;i<active_code.size();++i)
        if(i!=5 && i!=39 && i!=40)CHECK(active_code[i]==passive_code[i]);
    CHECK(rom==before && container==container_before);

	struct ExpectedAllocation {
		const char *name;
		uint32_t offset;
		uint32_t validation_size;
		uint32_t reservation_size;
	};
	static const ExpectedAllocation allocations[] = {
		{"check-load-patch-space",  0x2fcf00, 0x40,  0x0c},
		{"zero-scrap-patch-space",  0x2fcf80, 0x40,  0x08},
		{"put-scrap-patch-space",   0x2fcfc0, 0x40,  0x08},
		{"get-scrap-patch-space",   0x2fd000, 0x100, 0xa0},
		{"volume-mount-patch-space", kVolumeMountStubOffset, kVolumeMountStubValidation, kVolumeMountStubSize},
		{"address-map-patch-space", 0x2fd118, 0x128, 0x128},
		{"time-manager-patch-space",0x2fd240, 0x40,  0x40},
		{"irq-post-patch-space",    0x2fd280, 0x40,  0x40},
	};
	for (size_t i = 0; i < sizeof(allocations) / sizeof(allocations[0]); ++i) {
		const RomCompatSite *allocation = site_named(plan, allocations[i].name);
		CHECK(allocation != NULL);
		CHECK(allocation->offset == allocations[i].offset);
		CHECK(allocation->expected_preimage.size() == allocations[i].validation_size);
		CHECK(allocation->reservation_size == allocations[i].reservation_size);
	}

	const RomCompatSite *addr_map = site_named(plan, "address-map-patch-space");
	const RomCompatSite *elf = site_named(plan, "trampoline-elf");
	const RomCompatSite *entry = site_named(plan, "trampoline-entry");
	const RomCompatSite *data = site_named(plan, "trampoline-data-segment");
	const RomCompatSite *exec = site_named(plan, "trampoline-exec-segment");
	const RomCompatSite *shim = site_named(plan, "trampoline-ofci-shim");
	CHECK(addr_map && addr_map->offset == 0x2fd118);
	CHECK(addr_map->expected_preimage.size() == 0x128);
	CHECK(addr_map->reservation_size == 0x128);
	CHECK(elf && elf->offset == 0);
	CHECK(strcmp(fact_named(elf, "schema"), "v02.24/v02.27") == 0);
	CHECK(strcmp(fact_named(elf, "emulop-raise-decoded"), "0x0036d764") == 0);
	CHECK(strcmp(fact_named(elf, "emulop-loop-decoded"), "0x0036e9d8") == 0);
	CHECK(entry && entry->offset == 0x20f078);
	CHECK(strcmp(fact_named(entry, "launch-r2"), "0x001001e8") == 0);
	CHECK(strcmp(fact_named(entry, "initial-r1"), "0x00107030") == 0);
	CHECK(data && data->offset == 0x100000 && data->reservation_size == 0x19920);
	CHECK(exec && exec->offset == 0x200000 && exec->reservation_size == 0x10260);
	CHECK(shim && shim->offset == 0x211000 && shim->reservation_size == 4);
}

static void check_v0224_moved_shapes(void)
{
	std::vector<uint8_t> rom = fixture(0x31e618, (int16_t)-0x944, 0x97e2);
	std::vector<uint8_t> container = trampoline_elf();
	const RomCompatibilityPlan plan = rom_compat_build_stage2_slice2(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(plan.complete());
	CHECK(plan.sites().size() == plan.required_site_count());
	CHECK(site_named(plan, "cafpm-call-1")->offset == 0x3124e4);
	CHECK(rom_compat_be32(&site_named(plan, "cafpm-call-1")->expected_preimage[0]) == 0x4800c135);
	CHECK(rom_compat_be32(&site_named(plan, "cafpm-call-2")->expected_preimage[0]) == 0x4800c0b1);
	CHECK(site_named(plan, "ppc68k-dispatch-tail")->expected_preimage[10] == 0xf6);
	CHECK(site_named(plan, "ppc68k-dispatch-tail")->expected_preimage[11] == 0xbc);
	CHECK(site_named(plan, "adb-native-completion")->offset == 0x97e2);
}

static void check_v0213_slice1_shapes_and_refusals(void)
{
	std::vector<uint8_t> rom = fixture_v0213_slice1();
	const RomCompatibilityPlan plan = rom_compat_build_stage2_slice1(
		&rom[0], rom.size());
	CHECK(plan.complete());
	CHECK(plan.sites().size() == 5);

	const RomCompatSite *call1 = site_named(plan, "cafpm-call-1");
	const RomCompatSite *call2 = site_named(plan, "cafpm-call-2");
	const RomCompatSite *dispatch = site_named(plan, "ppc68k-dispatch-tail");
	CHECK(call1 && call1->offset == 0x311ba0 && call1->writes.size() == 1);
	CHECK(call2 && call2->offset == 0x311bf4 && call2->writes.empty());
	CHECK(strcmp(fact_named(call2, "operation"),
	             "dispatch-dominated-no-write") == 0);
	CHECK(dispatch && dispatch->offset == 0x311bf0);
	CHECK(dispatch->expected_preimage.size() == 20);
	CHECK(dispatch->writes.size() == 1);
	CHECK(dispatch->writes[0].offset == 0x311bf0);
	CHECK(dispatch->writes[0].postimage.size() == 20);
	CHECK(rom_compat_be32(&dispatch->writes[0].postimage[0]) == 0x80610634);
	CHECK(rom_compat_be32(&dispatch->writes[0].postimage[16]) == 0x4e800420);

	std::vector<uint8_t> duplicate_entry = rom;
	memcpy(&duplicate_entry[0x31d000], &rom[0x31c3c8], 24);
	const RomCompatibilityPlan entry_ambiguous = rom_compat_build_stage2_slice1(
		&duplicate_entry[0], duplicate_entry.size());
	CHECK(!entry_ambiguous.complete());
	CHECK(has_error(entry_ambiguous, "cafpm-call-pair", ROM_COMPAT_AMBIGUOUS));

	std::vector<uint8_t> duplicate_dispatch = rom;
	put_be32(duplicate_dispatch, 0x311c20, make_b_word(0x311c20, 0x313580));
	const RomCompatibilityPlan dispatch_ambiguous = rom_compat_build_stage2_slice1(
		&duplicate_dispatch[0], duplicate_dispatch.size());
	CHECK(!dispatch_ambiguous.complete());
	CHECK(has_error(dispatch_ambiguous, "ppc68k-dispatch-tail", ROM_COMPAT_AMBIGUOUS));

	std::vector<uint8_t> missing_tail = rom;
	put_be32(missing_tail, 0x313580, 0x60000000);
	const RomCompatibilityPlan tail_missing = rom_compat_build_stage2_slice1(
		&missing_tail[0], missing_tail.size());
	CHECK(!tail_missing.complete());
	CHECK(has_error(tail_missing, "ppc68k-dispatch-tail", ROM_COMPAT_MISSING));
}

static void check_unadmitted_904_shapes_refuse(void)
{
	std::vector<uint8_t> container = trampoline_elf();

	/* A v02.27-shaped image cannot broaden its admitted dispatch schema by
	 * substituting the provisional 9.0.4 displacement. */
	std::vector<uint8_t> rom = fixture(0x31f3b8, (int16_t)-0x920, 0x98a2);
	const RomCompatibilityPlan displacement = rom_compat_build_stage2_slice6(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(!displacement.complete());
	CHECK(site_named(displacement, "ppc68k-dispatch-tail") == NULL);
	CHECK(has_error(displacement, "ppc68k-dispatch-tail", ROM_COMPAT_SCHEMA_UNKNOWN));

	/* The provisional 0x9720 completion shape is not sufficient to select a
	 * fourth default profile while its exact ROM/Trampoline manifest is absent. */
	rom = fixture(0x31f3b8, (int16_t)-0x964, 0x9720);
	const RomCompatibilityPlan completion = rom_compat_build_stage2_slice6(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(!completion.complete());
	CHECK(site_named(completion, "adb-native-completion") != NULL);
	CHECK(site_named(completion, "patch68k-default-profile") == NULL);
	CHECK(has_error(completion, "patch68k-default-profile", ROM_COMPAT_SCHEMA_UNKNOWN));
}

static void check_errors_aggregate(void)
{
	std::vector<uint8_t> rom = fixture(0x31f3b8, (int16_t)-0x964, 0x98a2);
	std::vector<uint8_t> container = trampoline_elf();
	/* Duplicate completion, destroy the dispatch identity, and occupy patch space. */
	memcpy(&rom[0x18000], &rom[0x98a2], 10);
	put_be32(rom, 0x3126dc, 0x60000000);
	put_be32(rom, 0x2fd750, 0x12345678);
	const std::vector<uint8_t> before = rom;
	const RomCompatibilityPlan plan = rom_compat_build_stage2_slice2(
		&rom[0], rom.size(), &container[0], container.size());

	CHECK(!plan.complete());
	CHECK(plan.errors().size() == 3);
	CHECK(has_error(plan, "ppc68k-dispatch-tail", ROM_COMPAT_MISSING));
	CHECK(has_error(plan, "adb-native-completion", ROM_COMPAT_AMBIGUOUS));
	CHECK(has_error(plan, "adb-hle-callback-space", ROM_COMPAT_PREIMAGE));
	CHECK(site_named(plan, "cafpm-call-1") != NULL); /* Later failures do not hide earlier results. */
	CHECK(rom == before);
}

static void check_unknown_schema_and_branch_reach(void)
{
	std::vector<uint8_t> rom = fixture(0x31f3b8, (int16_t)-0x934, 0x98a2);
	std::vector<uint8_t> container = trampoline_elf();
	RomCompatProfile profile;
	profile.cafpm_redirect_offset = 0x05000000;
	const RomCompatibilityPlan plan = rom_compat_build_stage2_slice2(
		&rom[0], rom.size(), &container[0], container.size(), profile);
	CHECK(!plan.complete());
	CHECK(has_error(plan, "cafpm-call-1", ROM_COMPAT_BRANCH_REACH));
	CHECK(has_error(plan, "cafpm-call-2", ROM_COMPAT_BRANCH_REACH));
	CHECK(has_error(plan, "ppc68k-dispatch-tail", ROM_COMPAT_SCHEMA_UNKNOWN));
}

static void check_elf_schema_and_refusals(void)
{
	std::vector<uint8_t> rom = fixture(0x31f3b8, (int16_t)-0x964, 0x98a2);
	std::vector<uint8_t> rom_v0213 = rom;
	put_be32(rom_v0213, 0x310004, 0x02130009);
	memset(&rom_v0213[0x36d730], 0, 0x60);
	const uint32_t v0213_raise_words[] = {
		0x7ca803a6, 0x38c00010, 0x4e800021, 0x60000000,
		0x7ca803a6, 0x38c0002c, 0x4e800021, 0x60000000,
		0x80bf0804, 0x7ca803a6, 0x38c00028, 0x4e800021};
	put_words(rom_v0213, 0x36d740, v0213_raise_words, 12);
	memset(&rom_v0213[0x36e9c0], 0, 0x40);
	const uint32_t v0213_loop_words[] = {
		0x7c080120, 0x7c0103a6, 0xab780000, 0x537d1b78,
		0x7fa903a6, 0xaf780002, 0x4e800420};
	put_words(rom_v0213, 0x36e9cc, v0213_loop_words, 7);
	std::vector<uint8_t> v0213 = trampoline_elf_v0213();
	const RomCompatibilityPlan plan_v0213 = rom_compat_build_stage2_slice2(
		&rom_v0213[0], rom_v0213.size(), &v0213[0], v0213.size());
	CHECK(plan_v0213.complete());
	CHECK(strcmp(fact_named(site_named(plan_v0213, "trampoline-elf"), "schema"),
	             "v02.13") == 0);
	CHECK(strcmp(fact_named(site_named(plan_v0213, "trampoline-elf"),
	                        "emulop-raise-decoded"), "0x0036d754") == 0);
	CHECK(strcmp(fact_named(site_named(plan_v0213, "trampoline-elf"),
	                        "emulop-loop-decoded"), "0x0036e9d4") == 0);
	CHECK(strcmp(fact_named(site_named(plan_v0213, "trampoline-entry"), "launch-r2"),
	             "0x00100194") == 0);
	CHECK(strcmp(fact_named(site_named(plan_v0213, "trampoline-entry"), "initial-r1"),
	             "0x00105448") == 0);
	CHECK(site_named(plan_v0213, "trampoline-data-segment")->reservation_size == 0x164e8);
	CHECK(site_named(plan_v0213, "trampoline-exec-segment")->reservation_size == 0xcd78);
	CHECK(site_named(plan_v0213, "trampoline-ofci-shim")->offset == 0x20d000);

	const RomCompatibilityPlan plan_v0213_wrong_nk = rom_compat_build_stage2_slice2(
		&rom[0], rom.size(), &v0213[0], v0213.size());
	CHECK(!plan_v0213_wrong_nk.complete());
	CHECK(has_error(plan_v0213_wrong_nk, "trampoline-elf", ROM_COMPAT_SCHEMA_UNKNOWN));
	std::vector<uint8_t> current = trampoline_elf();
	const RomCompatibilityPlan plan_current_wrong_nk = rom_compat_build_stage2_slice2(
		&rom_v0213[0], rom_v0213.size(), &current[0], current.size());
	CHECK(!plan_current_wrong_nk.complete());
	CHECK(has_error(plan_current_wrong_nk, "trampoline-elf", ROM_COMPAT_SCHEMA_UNKNOWN));

	std::vector<uint8_t> v0213_bad_r2 = v0213;
	put_be32(v0213_bad_r2, 0x100 + 0xbd38 + 8, 0x001001e8);
	const RomCompatibilityPlan plan_v0213_bad_r2 = rom_compat_build_stage2_slice2(
		&rom_v0213[0], rom_v0213.size(), &v0213_bad_r2[0], v0213_bad_r2.size());
	CHECK(!plan_v0213_bad_r2.complete());
	CHECK(has_error(plan_v0213_bad_r2, "trampoline-entry", ROM_COMPAT_SCHEMA_UNKNOWN));

	std::vector<uint8_t> v0213_bad_r1 = v0213;
	put_be32(v0213_bad_r1, 0xcf00 + 0x190, 0x0010544c);
	const RomCompatibilityPlan plan_v0213_bad_r1 = rom_compat_build_stage2_slice2(
		&rom_v0213[0], rom_v0213.size(), &v0213_bad_r1[0], v0213_bad_r1.size());
	CHECK(!plan_v0213_bad_r1.complete());
	CHECK(has_error(plan_v0213_bad_r1, "trampoline-entry", ROM_COMPAT_SCHEMA_UNKNOWN));

	std::vector<uint8_t> v0213_bad_raise = rom_v0213;
	put_be32(v0213_bad_raise, 0x36d754, 0x38c00028);
	const RomCompatibilityPlan plan_v0213_bad_raise = rom_compat_build_stage2_slice2(
		&v0213_bad_raise[0], v0213_bad_raise.size(), &v0213[0], v0213.size());
	CHECK(!plan_v0213_bad_raise.complete());
	CHECK(has_error(plan_v0213_bad_raise, "trampoline-emulop-bridge", ROM_COMPAT_MISSING));

	std::vector<uint8_t> v0213_ambiguous_loop = rom_v0213;
	memcpy(&v0213_ambiguous_loop[0x36ea40], &rom_v0213[0x36e9cc], 28);
	const RomCompatibilityPlan plan_v0213_ambiguous_loop = rom_compat_build_stage2_slice2(
		&v0213_ambiguous_loop[0], v0213_ambiguous_loop.size(), &v0213[0], v0213.size());
	CHECK(!plan_v0213_ambiguous_loop.complete());
	CHECK(has_error(plan_v0213_ambiguous_loop, "trampoline-emulop-bridge",
	                ROM_COMPAT_AMBIGUOUS));

	std::vector<uint8_t> v0228 = trampoline_elf(0x6c08);
	std::vector<uint8_t> rom_v0228 = rom;
	put_be32(rom_v0228, 0x310004, 0x0228000c);
	const RomCompatibilityPlan plan_v0228 = rom_compat_build_stage2_slice2(
		&rom_v0228[0], rom_v0228.size(), &v0228[0], v0228.size());
	CHECK(plan_v0228.complete());
	CHECK(strcmp(fact_named(site_named(plan_v0228, "trampoline-elf"), "schema"), "v02.28") == 0);
	CHECK(strcmp(fact_named(site_named(plan_v0228, "trampoline-entry"), "initial-r1"),
	             "0x00107078") == 0);
	CHECK(site_named(plan_v0228, "trampoline-data-segment")->reservation_size == 0x19968);

	const RomCompatibilityPlan plan_missing =
		rom_compat_build_stage2_slice2(&rom[0], rom.size(), NULL, 0);
	CHECK(!plan_missing.complete());
	CHECK(has_error(plan_missing, "trampoline-elf", ROM_COMPAT_MISSING));

	std::vector<uint8_t> malformed(64, 0);
	malformed[0] = 0x7f; malformed[1] = 'E'; malformed[2] = 'L'; malformed[3] = 'F';
	const RomCompatibilityPlan plan_malformed = rom_compat_build_stage2_slice2(
		&rom[0], rom.size(), &malformed[0], malformed.size());
	CHECK(!plan_malformed.complete());
	CHECK(has_error(plan_malformed, "trampoline-elf", ROM_COMPAT_SCHEMA_UNKNOWN));

	std::vector<uint8_t> bad_entry = trampoline_elf();
	put_be32(bad_entry, 0x100 + 0xf078 + 8, 0x00080000);
	const RomCompatibilityPlan plan_bad_entry = rom_compat_build_stage2_slice2(
		&rom[0], rom.size(), &bad_entry[0], bad_entry.size());
	CHECK(!plan_bad_entry.complete());
	CHECK(has_error(plan_bad_entry, "trampoline-entry", ROM_COMPAT_SCHEMA_UNKNOWN));

	std::vector<uint8_t> bss_r2 = trampoline_elf();
	put_be32(bss_r2, 0x100 + 0xf078 + 8, 0x00110000);
	const RomCompatibilityPlan plan_bss_r2 = rom_compat_build_stage2_slice2(
		&rom[0], rom.size(), &bss_r2[0], bss_r2.size());
	CHECK(!plan_bss_r2.complete());
	CHECK(has_error(plan_bss_r2, "trampoline-entry", ROM_COMPAT_SCHEMA_UNKNOWN));

	std::vector<uint8_t> segment_start_r2 = trampoline_elf();
	put_be32(segment_start_r2, 0x100 + 0xf078 + 8, 0x00100000);
	const RomCompatibilityPlan plan_segment_start_r2 = rom_compat_build_stage2_slice2(
		&rom[0], rom.size(), &segment_start_r2[0], segment_start_r2.size());
	CHECK(!plan_segment_start_r2.complete());
	CHECK(has_error(plan_segment_start_r2, "trampoline-entry", ROM_COMPAT_SCHEMA_UNKNOWN));

	std::vector<uint8_t> zero_r2_backing = trampoline_elf();
	put_be32(zero_r2_backing, 0x10400 + 0x1e4, 0);
	const RomCompatibilityPlan plan_zero_r2_backing = rom_compat_build_stage2_slice2(
		&rom[0], rom.size(), &zero_r2_backing[0], zero_r2_backing.size());
	CHECK(!plan_zero_r2_backing.complete());
	CHECK(has_error(plan_zero_r2_backing, "trampoline-entry", ROM_COMPAT_SCHEMA_UNKNOWN));

	std::vector<uint8_t> moved_data_offset = trampoline_elf();
	put_be32(moved_data_offset, 84 + 4, 0x000103fc);
	const RomCompatibilityPlan plan_moved_data_offset = rom_compat_build_stage2_slice2(
		&rom[0], rom.size(), &moved_data_offset[0], moved_data_offset.size());
	CHECK(!plan_moved_data_offset.complete());
	CHECK(has_error(plan_moved_data_offset, "trampoline-elf", ROM_COMPAT_SCHEMA_UNKNOWN));

	std::vector<uint8_t> unknown = trampoline_elf();
	put_be32(unknown, 84 + 20, 0x19924);
	const RomCompatibilityPlan plan_unknown = rom_compat_build_stage2_slice2(
		&rom[0], rom.size(), &unknown[0], unknown.size());
	CHECK(!plan_unknown.complete());
	CHECK(has_error(plan_unknown, "trampoline-elf", ROM_COMPAT_SCHEMA_UNKNOWN));

	std::vector<uint8_t> one = trampoline_elf();
	std::vector<uint8_t> two = one;
	two.insert(two.end(), one.begin(), one.end());
	const RomCompatibilityPlan plan_ambiguous =
		rom_compat_build_stage2_slice2(&rom[0], rom.size(), &two[0], two.size());
	CHECK(!plan_ambiguous.complete());
	CHECK(has_error(plan_ambiguous, "trampoline-elf", ROM_COMPAT_AMBIGUOUS));
}

static void check_allocation_and_overlap_refusals(void)
{
	std::vector<uint8_t> rom = fixture(0x31f3b8, (int16_t)-0x964, 0x98a2);
	std::vector<uint8_t> container = trampoline_elf();

	RomCompatProfile empty_manifest;
	empty_manifest.active_allocations.clear();
	const RomCompatibilityPlan plan_empty_manifest = rom_compat_build_stage2_slice2(
		&rom[0], rom.size(), &container[0], container.size(), empty_manifest);
	CHECK(!plan_empty_manifest.complete());
	CHECK(plan_empty_manifest.required_site_count() == 18);
	CHECK(has_error(plan_empty_manifest, "check-load-patch-space", ROM_COMPAT_MISSING));
	CHECK(has_error(plan_empty_manifest, "irq-post-patch-space", ROM_COMPAT_MISSING));

	RomCompatProfile missing_recipe;
	missing_recipe.active_allocations.erase(missing_recipe.active_allocations.begin() + 3);
	const RomCompatibilityPlan plan_missing_recipe = rom_compat_build_stage2_slice2(
		&rom[0], rom.size(), &container[0], container.size(), missing_recipe);
	CHECK(!plan_missing_recipe.complete());
	CHECK(has_error(plan_missing_recipe, "get-scrap-patch-space", ROM_COMPAT_MISSING));

	RomCompatProfile duplicate_recipe;
	duplicate_recipe.active_allocations.push_back(duplicate_recipe.active_allocations[0]);
	const RomCompatibilityPlan plan_duplicate_recipe = rom_compat_build_stage2_slice2(
		&rom[0], rom.size(), &container[0], container.size(), duplicate_recipe);
	CHECK(!plan_duplicate_recipe.complete());
	CHECK(has_error(plan_duplicate_recipe, "check-load-patch-space", ROM_COMPAT_AMBIGUOUS));

	RomCompatProfile substituted_recipe;
	substituted_recipe.active_allocations[0].name = "same-sized-unknown-patch-space";
	const RomCompatibilityPlan plan_substituted_recipe = rom_compat_build_stage2_slice2(
		&rom[0], rom.size(), &container[0], container.size(), substituted_recipe);
	CHECK(!plan_substituted_recipe.complete());
	CHECK(has_error(plan_substituted_recipe, "check-load-patch-space", ROM_COMPAT_MISSING));
	CHECK(has_error(plan_substituted_recipe, "allocation-manifest", ROM_COMPAT_SCHEMA_UNKNOWN));

	RomCompatProfile shrunken_addrmap;
	shrunken_addrmap.active_allocations[4].validation_size = 4;
	shrunken_addrmap.active_allocations[4].reservation_size = 4;
	put_be32(rom, 0x2fd218, 0x12345678);
	const RomCompatibilityPlan plan_shrunken_addrmap = rom_compat_build_stage2_slice2(
		&rom[0], rom.size(), &container[0], container.size(), shrunken_addrmap);
	CHECK(!plan_shrunken_addrmap.complete());
	CHECK(has_error(plan_shrunken_addrmap, "address-map-patch-space",
	                ROM_COMPAT_SCHEMA_UNKNOWN));

	rom = fixture(0x31f3b8, (int16_t)-0x964, 0x98a2);
	RomCompatProfile shrunken_checkload;
	shrunken_checkload.active_allocations[0].reservation_size = 4;
	const RomCompatibilityPlan plan_shrunken_checkload = rom_compat_build_stage2_slice2(
		&rom[0], rom.size(), &container[0], container.size(), shrunken_checkload);
	CHECK(!plan_shrunken_checkload.complete());
	CHECK(has_error(plan_shrunken_checkload, "check-load-patch-space",
	                ROM_COMPAT_SCHEMA_UNKNOWN));

	put_be32(rom, 0x2fcf00, 0x12345678);
	const RomCompatibilityPlan plan_occupied = rom_compat_build_stage2_slice2(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(!plan_occupied.complete());
	CHECK(has_error(plan_occupied, "check-load-patch-space", ROM_COMPAT_PREIMAGE));

	rom = fixture(0x31f3b8, (int16_t)-0x964, 0x98a2);
	put_be32(rom, 0x2fd218, 0x12345678); /* Beyond the old 0x100-byte AddrMap guard. */
	const RomCompatibilityPlan plan_addrmap_tail = rom_compat_build_stage2_slice2(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(!plan_addrmap_tail.complete());
	CHECK(has_error(plan_addrmap_tail, "address-map-patch-space", ROM_COMPAT_PREIMAGE));

	rom = fixture(0x31f3b8, (int16_t)-0x964, 0x98a2);
	RomCompatProfile overlap;
	overlap.active_allocations[0].offset = overlap.adb_callback_offset;
	const RomCompatibilityPlan plan_overlap = rom_compat_build_stage2_slice2(
		&rom[0], rom.size(), &container[0], container.size(), overlap);
	CHECK(!plan_overlap.complete());
	CHECK(has_error(plan_overlap, "whole-plan", ROM_COMPAT_OVERLAP));

	RomCompatProfile cross_space;
	cross_space.active_allocations[0].offset = 0x100000;
	const RomCompatibilityPlan plan_cross_space = rom_compat_build_stage2_slice2(
		&rom[0], rom.size(), &container[0], container.size(), cross_space);
	CHECK(plan_cross_space.complete()); /* Same numeric range as ELF data, different address space. */

	RomCompatProfile aperture;
	aperture.guest_ram_aperture_top = 0x211000;
	const RomCompatibilityPlan plan_aperture = rom_compat_build_stage2_slice2(
		&rom[0], rom.size(), &container[0], container.size(), aperture);
	CHECK(!plan_aperture.complete());
	CHECK(has_error(plan_aperture, "trampoline-ofci-shim", ROM_COMPAT_INPUT_RANGE));

	RomCompatProfile short_shim;
	short_shim.ofci_shim_reservation = 1;
	const RomCompatibilityPlan plan_short_shim = rom_compat_build_stage2_slice2(
		&rom[0], rom.size(), &container[0], container.size(), short_shim);
	CHECK(!plan_short_shim.complete());
	CHECK(has_error(plan_short_shim, "trampoline-ofci-shim", ROM_COMPAT_SCHEMA_UNKNOWN));
}

static void check_slice3_pinned_control(void)
{
	std::vector<uint8_t> rom = fixture(0x31f3b8, (int16_t)-0x964, 0x98a2);
	std::vector<uint8_t> container = trampoline_elf();
	const std::vector<uint8_t> before = rom;
	const std::vector<uint8_t> container_before = container;
	const RomCompatibilityPlan plan = rom_compat_build_stage2_slice3(
		&rom[0], rom.size(), &container[0], container.size());

	CHECK(plan.complete());
	CHECK(plan.required_site_count() == 31);
	CHECK(plan.sites().size() == 31);
	CHECK(strcmp(plan.coverage(), "stage2-slice3") == 0);
	CHECK(rom == before);
	CHECK(container == container_before);

	const RomCompatSite *virt = site_named(plan, "nk-virt2phys");
	const RomCompatSite *ppc_mode = site_named(plan, "nk-ppc-exception-mode");
	const RomCompatSite *save = site_named(plan, "nk-save-fpu");
	const RomCompatSite *restore_caller = site_named(plan, "nk-restore-fpu-caller");
	const RomCompatSite *m68k_mode = site_named(plan, "nk-68k-exception-mode");
	const RomCompatSite *restore = site_named(plan, "nk-restore-fpu-trap");
	const RomCompatSite *tail = site_named(plan, "nk-trap-return-tail");
	const RomCompatSite *riser = site_named(plan, "nk-ee-riser-space");
	const RomCompatSite *irq = site_named(plan, "nk-irq-post-leg");
	const RomCompatSite *irq_space = site_named(plan, "irq-post-patch-space");
	const RomCompatSite *selector_0a = site_named(plan, "nk-fe0a-selector-0a");
	const RomCompatSite *selector_11 = site_named(plan, "nk-fe0a-selector-0x11");
	const RomCompatSite *lookup = site_named(plan, "nk-fe0a-page-lookup");
	const RomCompatSite *kernel_write = site_named(plan, "nk-fe0a-kernel-write");
	CHECK(virt && virt->offset == 0x314420 && virt->writes.size() == 2);
	CHECK(ppc_mode && ppc_mode->offset == 0x3143c4 && ppc_mode->writes.size() == 1);
	CHECK(save && save->offset == 0x313ecc && save->writes.size() == 4);
	CHECK(strcmp(fact_named(save, "caller"), "0x00312bd4") == 0);
	CHECK(restore_caller && restore_caller->offset == 0x312c18 &&
	      restore_caller->writes.size() == 1);
	CHECK(m68k_mode && m68k_mode->offset == 0x312afc && m68k_mode->writes.size() == 1);
	CHECK(restore && restore->offset == 0x313e18 && restore->writes.size() == 6);
	CHECK(tail && tail->offset == 0x3244d8 && tail->writes.size() == 2);
	CHECK(tail->expected_preimage.size() == 80);
	CHECK(write_at(tail, 0x324524) != NULL);
	CHECK(strcmp(fact_named(tail, "reload-start"), "0x003244e4") == 0);
	CHECK(strcmp(fact_named(tail, "reload-end"), "0x00324528") == 0);
	CHECK(riser && riser->offset == 0x315624 && riser->reservation_size == 0x1c);
	CHECK(riser->writes.size() == 1 && riser->writes[0].postimage.size() == 0x1c);
	CHECK(strcmp(fact_named(riser, "schema"), "branch-skipped-nop-reservation") == 0);
	CHECK(strcmp(fact_named(riser, "run-end"), "0x00315800") == 0);
	CHECK(irq && irq->offset == 0x325518 && irq->writes.size() == 1);
	CHECK(irq_space && irq_space->writes.size() == 1 &&
	      irq_space->writes[0].postimage.size() == 0x30);
	CHECK(selector_0a && selector_0a->offset == 0x318cf8 &&
	      selector_0a->writes.size() == 1);
	CHECK(selector_11 && selector_11->offset == 0x319264 &&
	      selector_11->writes.size() == 1);
	CHECK(lookup && lookup->offset == 0x319a00 && lookup->writes.size() == 2);
	CHECK(kernel_write && kernel_write->offset == 0x319430 &&
	      kernel_write->writes.size() == 1);

	CHECK(rom_compat_be32(&write_at(virt, 0x314428)->preimage[0]) == 0x48001091);
	CHECK(rom_compat_be32(&write_at(virt, 0x314428)->postimage[0]) == 0x7f7fdb78);
	CHECK(rom_compat_be32(&write_at(save, 0x312bd4)->postimage[0]) == 0x480012f9);
	CHECK(rom_compat_be32(&write_at(restore_caller, 0x312c24)->postimage[0]) == 0x480011fd);
	CHECK(rom_compat_be32(&write_at(restore, 0x313c64)->postimage[0]) == 0x480001b5);
	CHECK(rom_compat_be32(&write_at(tail, 0x3244d8)->postimage[8]) == 0x4bff1144);
	CHECK(rom_compat_be32(&write_at(tail, 0x324524)->postimage[0]) == 0x4e800420);
	CHECK(rom_compat_be32(&riser->writes[0].postimage[24]) == 0x4800eea8);
	CHECK(rom_compat_be32(&irq->writes[0].postimage[0]) == 0x4bfd7d5c);
	CHECK(rom_compat_be32(&irq_space->writes[0].postimage[44]) == 0x4802827c);
	CHECK(rom_compat_be32(&selector_0a->writes[0].postimage[0]) == 0x7c832378);
	CHECK(rom_compat_be32(&selector_11->writes[0].postimage[12]) == 0x429ff540);
	CHECK(rom_compat_be32(&write_at(lookup, 0x319a00)->postimage[0]) == 0x54906026);
	CHECK(rom_compat_be32(&write_at(lookup, 0x319a0c)->postimage[0]) == 0x62100121);
	CHECK(rom_compat_be32(&kernel_write->writes[0].postimage[0]) == 0x60000000);
}

static void check_slice3_v0224_control(void)
{
	std::vector<uint8_t> rom = fixture(0x31e618, (int16_t)-0x944, 0x97e2);
	std::vector<uint8_t> container = trampoline_elf();
	const RomCompatibilityPlan plan = rom_compat_build_stage2_slice3(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(plan.complete());
	CHECK(site_named(plan, "nk-virt2phys")->offset == 0x314440);
	CHECK(site_named(plan, "nk-save-fpu")->offset == 0x313eec);
	CHECK(site_named(plan, "nk-restore-fpu-trap")->offset == 0x313e38);
	CHECK(site_named(plan, "nk-trap-return-tail")->offset == 0x32362c);
	CHECK(site_named(plan, "nk-irq-post-leg")->offset == 0x324658);
	CHECK(site_named(plan, "nk-fe0a-selector-0a")->offset == 0x3180e4);
	CHECK(site_named(plan, "nk-fe0a-selector-0x11")->offset == 0x318650);
	CHECK(site_named(plan, "nk-fe0a-page-lookup")->offset == 0x318dec);
	CHECK(site_named(plan, "nk-fe0a-kernel-write")->offset == 0x31881c);
	CHECK(site_named(plan, "nk-ee-riser-space")->offset == 0x315604);
	CHECK(strcmp(fact_named(site_named(plan, "nk-ee-riser-space"), "schema"),
	             "branch-skipped-nop-reservation") == 0);
}

static void check_slice3_v0213_variants(void)
{
	std::vector<uint8_t> rom = fixture_v0213_slice1();
	std::vector<uint8_t> container = trampoline_elf_v0213();
	const RomCompatibilityPlan plan = rom_compat_build_stage2_slice3(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(plan.complete());
	CHECK(plan.sites().size() == 31);
	CHECK(site_named(plan, "nk-virt2phys")->offset == 0x313414);
	const RomCompatSite *tail = site_named(plan, "nk-trap-return-tail");
	CHECK(tail && tail->offset == 0x31f89c);
	CHECK(tail->expected_preimage.size() == 56);
	CHECK(write_at(tail, 0x31f8d0) != NULL);
	CHECK(strcmp(fact_named(tail, "reload-start"), "0x0031f8a8") == 0);
	CHECK(strcmp(fact_named(tail, "reload-end"), "0x0031f8d4") == 0);
	const RomCompatSite *riser = site_named(plan, "nk-ee-riser-space");
	CHECK(riser && riser->offset == 0x317f24);
	CHECK(strcmp(fact_named(riser, "schema"), "branch-skipped-nop-reservation") == 0);
	const RomCompatSite *irq = site_named(plan, "nk-irq-post-leg");
	CHECK(irq && irq->offset == 0x31a8e8 && irq->writes.empty());
	CHECK(strcmp(fact_named(irq, "operation"), "validated-no-write") == 0);
	CHECK(strcmp(fact_named(irq, "schema"), "v02.13-native-deferred-mask") == 0);
	CHECK(strcmp(fact_named(irq, "producer-store"), "0x0031a900") == 0);
	CHECK(strcmp(fact_named(irq, "restore-capture"), "0x0031fa48") == 0);
	CHECK(strcmp(fact_named(irq, "restore-reapply"), "0x0031fac4") == 0);
	CHECK(site_named(plan, "irq-post-patch-space")->writes.empty());
	CHECK(site_named(plan, "nk-fe0a-selector-0a")->offset == 0x316b28);
	CHECK(site_named(plan, "nk-fe0a-selector-0x11")->offset == 0x316ebc);
	CHECK(site_named(plan, "nk-fe0a-page-lookup")->offset == 0x317474);
	CHECK(site_named(plan, "nk-fe0a-kernel-write")->offset == 0x316fe8);

	std::vector<uint8_t> mixed = rom;
	put_be32(mixed, 0x31341c, 0x48001091);
	put_be32(mixed, 0x313424, 0x418200c4);
	const RomCompatibilityPlan mixed_virt = rom_compat_build_stage2_slice3(
		&mixed[0], mixed.size(), &container[0], container.size());
	CHECK(has_error(mixed_virt, "nk-virt2phys", ROM_COMPAT_PREIMAGE));

	mixed = rom;
	put_be32(mixed, 0x316b2c, 0x409ffab4);
	const RomCompatibilityPlan mixed_selector = rom_compat_build_stage2_slice3(
		&mixed[0], mixed.size(), &container[0], container.size());
	CHECK(has_error(mixed_selector, "nk-fe0a-selector-0a", ROM_COMPAT_PREIMAGE));

	mixed = rom;
	put_be32(mixed, 0x317f24, 0x7f80b80e);
	const RomCompatibilityPlan mixed_riser = rom_compat_build_stage2_slice3(
		&mixed[0], mixed.size(), &container[0], container.size());
	CHECK(has_error(mixed_riser, "nk-ee-riser-space", ROM_COMPAT_MISSING));

	mixed = rom;
	put_be32(mixed, 0x31a900, 0x9221f8d0);
	const RomCompatibilityPlan mixed_irq_producer = rom_compat_build_stage2_slice3(
		&mixed[0], mixed.size(), &container[0], container.size());
	CHECK(has_error(mixed_irq_producer, "nk-irq-post-leg", ROM_COMPAT_MISSING));

	mixed = rom;
	put_be32(mixed, 0x31fac4, 0x7dadeb79);
	const RomCompatibilityPlan mixed_irq_consumer = rom_compat_build_stage2_slice3(
		&mixed[0], mixed.size(), &container[0], container.size());
	CHECK(has_error(mixed_irq_consumer, "nk-irq-post-leg", ROM_COMPAT_MISSING));

	mixed = rom;
	put_bytes(mixed, 0x310100, &rom[0x31a8e8], 32);
	const RomCompatibilityPlan ambiguous_irq_producer = rom_compat_build_stage2_slice3(
		&mixed[0], mixed.size(), &container[0], container.size());
	CHECK(has_error(ambiguous_irq_producer, "nk-irq-post-leg", ROM_COMPAT_AMBIGUOUS));
}

static void check_slice3_refusals(void)
{
	std::vector<uint8_t> container = trampoline_elf();
	std::vector<uint8_t> rom = fixture(0x31f3b8, (int16_t)-0x964, 0x98a2);
	const std::vector<uint8_t> pristine = rom;

	put_be32(rom, 0x314428, 0x48001095); /* Search anchor remains intact. */
	const RomCompatibilityPlan plan_virt = rom_compat_build_stage2_slice3(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(!plan_virt.complete());
	CHECK(has_error(plan_virt, "nk-virt2phys", ROM_COMPAT_PREIMAGE));

	rom = pristine;
	put_be32(rom, 0x313e28, 0x7d0000a7); /* Restore body +0x10, outside anchor. */
	const RomCompatibilityPlan plan_restore = rom_compat_build_stage2_slice3(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(!plan_restore.complete());
	CHECK(has_error(plan_restore, "nk-restore-fpu-trap", ROM_COMPAT_PREIMAGE));

	rom = pristine;
	put_be32(rom, 0x318cfc, 0x409ffa00); /* 0x0a fallthrough, outside marker. */
	const RomCompatibilityPlan plan_0a = rom_compat_build_stage2_slice3(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(plan_0a, "nk-fe0a-selector-0a", ROM_COMPAT_PREIMAGE));

	rom = pristine;
	put_be32(rom, 0x319270, 0x409ff500); /* Only the marker's first byte is shared. */
	const RomCompatibilityPlan plan_11 = rom_compat_build_stage2_slice3(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(plan_11, "nk-fe0a-selector-0x11", ROM_COMPAT_PREIMAGE));

	rom = pristine;
	put_be32(rom, 0x318d04, 0x4b000000); /* Survives the three-word 0x0a rewrite. */
	const RomCompatibilityPlan plan_0a_survivor = rom_compat_build_stage2_slice3(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(plan_0a_survivor, "nk-fe0a-selector-0a", ROM_COMPAT_PREIMAGE));

	rom = pristine;
	put_be32(rom, 0x315624, 0x12345678);
	const RomCompatibilityPlan plan_riser_preimage = rom_compat_build_stage2_slice3(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(plan_riser_preimage, "nk-ee-riser-space", ROM_COMPAT_MISSING));

	rom = pristine;
	rom = pristine;
	put_be32(rom, 0x31affc, make_b_word(0x31affc, 0x31b1dc));
	for (uint32_t offset = 0x31b000; offset < 0x31b1dc; offset += 4)
		put_be32(rom, offset, 0x60000000);
	const RomCompatibilityPlan plan_ambiguous_riser = rom_compat_build_stage2_slice3(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(plan_ambiguous_riser, "nk-ee-riser-space", ROM_COMPAT_AMBIGUOUS));

	RomCompatProfile short_riser;
	short_riser.ee_riser_reservation = 4;
	const RomCompatibilityPlan plan_short_riser = rom_compat_build_stage2_slice3(
		&pristine[0], pristine.size(), &container[0], container.size(), short_riser);
	CHECK(has_error(plan_short_riser, "nk-ee-riser-space", ROM_COMPAT_INPUT_RANGE));

	RomCompatProfile irq_off;
	irq_off.irq_post_required = false;
	const RomCompatibilityPlan plan_irq_off = rom_compat_build_stage2_slice3(
		&pristine[0], pristine.size(), &container[0], container.size(), irq_off);
	CHECK(!plan_irq_off.complete());
	CHECK(has_error(plan_irq_off, "nk-irq-post-leg", ROM_COMPAT_SCHEMA_UNKNOWN));

	rom = pristine;
	put_be32(rom, 0x312bd4, 0x408212f8); /* Same target, but LK cleared. */
	const RomCompatibilityPlan plan_branch_schema = rom_compat_build_stage2_slice3(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(!plan_branch_schema.complete());
	CHECK(has_error(plan_branch_schema, "nk-save-fpu", ROM_COMPAT_SCHEMA_UNKNOWN));

	rom = pristine;
	const uint32_t restore_decoy_words[] = {
		0x810600f4, 0x814600fc, 0x7d0903a6, 0x40820001};
	put_words(rom, 0x310100, restore_decoy_words, 4);
	const RomCompatibilityPlan plan_restore_decoy = rom_compat_build_stage2_slice3(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(!plan_restore_decoy.complete());
	CHECK(has_error(plan_restore_decoy, "nk-restore-fpu-caller", ROM_COMPAT_AMBIGUOUS));

	rom = pristine;
	const uint32_t duplicate_caller = 0x312d00;
	const uint32_t duplicate_words[] = {
		0x93a601ec, 0x93c601f4, 0x93e601fc,
		0x40820001 | ((0x313ecc - (duplicate_caller + 12)) & 0xfffc)};
	put_words(rom, duplicate_caller, duplicate_words, 4);
	const RomCompatibilityPlan plan_fpu_ambiguous = rom_compat_build_stage2_slice3(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(plan_fpu_ambiguous, "nk-save-fpu", ROM_COMPAT_AMBIGUOUS));

	rom = pristine;
	memcpy(&rom[0x100000], &rom[0x314420], 8); /* Would win legacy whole-image fallback. */
	const RomCompatibilityPlan plan_whole_image_decoy = rom_compat_build_stage2_slice3(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(plan_whole_image_decoy, "nk-virt2phys", ROM_COMPAT_AMBIGUOUS));

	rom = pristine;
	static const uint8_t suspend_pattern[] = {
		0x7c,0x88,0x68,0x39, 0x41,0x9d};
	put_bytes(rom, 0x315000, suspend_pattern, sizeof(suspend_pattern));
	const RomCompatibilityPlan plan_suspend = rom_compat_build_stage2_slice3(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(plan_suspend, "nk-suspend-exclusion", ROM_COMPAT_SCHEMA_UNKNOWN));

	rom = pristine;
	put_be32(rom, 0x319a0c, 0x12345678); /* Remove the real adjacent lookup. */
	put_be32(rom, 0x317000, 0x81e106b0);
	static const uint8_t page_lookup_pattern[] = {
		0x7e,0x0f,0x40,0x6e, 0x81,0xc1,0x06,0xa4, 0x7e,0x00,0x71,0x20};
	put_bytes(rom, 0x31700c, page_lookup_pattern, sizeof(page_lookup_pattern));
	const RomCompatibilityPlan plan_disconnected_lookup = rom_compat_build_stage2_slice3(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(plan_disconnected_lookup, "nk-fe0a-page-lookup",
	                ROM_COMPAT_SCHEMA_UNKNOWN));

	rom = pristine;
	memcpy(&rom[0x326000], &rom[0x3244d8], 80);
	put_be32(rom, 0x319438, 0x12345678); /* Independent later signature failure. */
	const std::vector<uint8_t> multi_before = rom;
	const std::vector<uint8_t> container_before = container;
	const RomCompatibilityPlan plan_multi = rom_compat_build_stage2_slice3(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(!plan_multi.complete());
	CHECK(has_error(plan_multi, "nk-trap-return-tail", ROM_COMPAT_AMBIGUOUS));
	CHECK(has_error(plan_multi, "nk-fe0a-kernel-write", ROM_COMPAT_MISSING));
	CHECK(rom == multi_before);
	CHECK(container == container_before);
}

static void check_slice4_pinned_control(void)
{
	std::vector<uint8_t> rom = fixture(0x31f3b8, (int16_t)-0x964, 0x98a2);
	std::vector<uint8_t> container = trampoline_elf();
	const std::vector<uint8_t> before = rom;
	const std::vector<uint8_t> container_before = container;
	const RomCompatibilityPlan plan = rom_compat_build_stage2_slice4(
		&rom[0], rom.size(), &container[0], container.size());

	CHECK(plan.complete());
	CHECK(plan.required_site_count() == 45);
	CHECK(plan.sites().size() == 45);
	CHECK(strcmp(plan.coverage(), "stage2-slice4") == 0);
	CHECK(rom == before);
	CHECK(container == container_before);

	const RomCompatSite *config = site_named(plan, "nkboot-config-info");
	const RomCompatSite *sr = site_named(plan, "nkboot-sr-init");
	const RomCompatSite *pvr1 = site_named(plan, "nkboot-pvr-primary");
	const RomCompatSite *sprg = site_named(plan, "nkboot-sprg3-mq-dec");
	const RomCompatSite *msr = site_named(plan, "nkboot-msr");
	const RomCompatSite *sprg2 = site_named(plan, "nkboot-sprg3-secondary");
	const RomCompatSite *pvrs = site_named(plan, "nkboot-pvr-secondary");
	const RomCompatSite *sdr1 = site_named(plan, "nkboot-sdr1-skip-anchor");
	const RomCompatSite *pgtb = site_named(plan, "nkboot-pgtb-skip-anchor");
	const RomCompatSite *desc = site_named(plan, "nkboot-page-desc-skip-anchor");
	const RomCompatSite *stub = site_named(plan, "nkboot-cafpm-stub");
	const RomCompatSite *cap = site_named(plan, "nkboot-page-desc-cap");
	const RomCompatSite *sr2 = site_named(plan, "nkboot-sr-load2");
	const RomCompatSite *pm = site_named(plan, "nkboot-pm-check");
	CHECK(config && config->offset == 0x30d09c && config->writes.size() == 7);
	CHECK(rom_compat_be32(&write_at(config, 0x30d09c)->postimage[0]) == 0x68ffe000);
	CHECK(rom_compat_be32(&write_at(config, 0x30d0a8)->postimage[0]) == 0x50480000);
	CHECK(rom_compat_be32(&write_at(config, 0x30dfd8)->postimage[0]) == 0x5000002a);
	CHECK(sr && sr->offset == 0x3106f8 && sr->writes.size() == 3);
	CHECK(rom_compat_be32(&write_at(sr, 0x310008)->postimage[0]) == 0x480006f0);
	CHECK(rom_compat_be32(&write_at(sr, 0x3106f8)->postimage[0]) == 0x80202804);
	CHECK(rom_compat_be32(&write_at(sr, 0x3106f8)->postimage[4]) == 0x3da068fb);
	CHECK(rom_compat_be32(&write_at(sr, 0x3106f8)->postimage[12]) == 0x3de00006);
	CHECK(pvr1 && pvr1->offset == 0x3104f8 && pvr1->writes.size() == 1);
	CHECK(sprg && sprg->offset == 0x3113b8 && sprg->writes.size() == 3);
	CHECK(strcmp(fact_named(sprg, "dec-write"), "0x003113c0") == 0);
	CHECK(msr && msr->offset == 0x311400 && msr->writes.size() == 1);
	CHECK(sprg2 && sprg2->offset == 0x311548 && sprg2->writes.size() == 1);
	CHECK(pvrs && pvrs->offset == 0x311824 && pvrs->writes.size() == 3);
	CHECK(strcmp(fact_named(pvrs, "unmodified-third-r23"), "0x00311894") == 0);
	CHECK(strcmp(fact_named(pvrs, "r9-site"), "0x00318670") == 0);
	CHECK(sdr1 && sdr1->offset == 0x311fd4 && sdr1->writes.empty());
	CHECK(pgtb && pgtb->offset == 0x311ff4 && pgtb->writes.empty());
	CHECK(desc && desc->offset == 0x3121d4 && desc->writes.empty());
	CHECK(stub && stub->offset == 0x30d600 && stub->reservation_size == 0x88);
	CHECK(stub->writes.size() == 1 && stub->writes[0].postimage.size() == 0x88);
	for (size_t i = 0; i < sizeof(expected_legacy_stub) / sizeof(expected_legacy_stub[0]); ++i)
		CHECK(rom_compat_be32(&stub->writes[0].postimage[i * 4]) == expected_legacy_stub[i]);
	CHECK(rom_compat_be32(&stub->writes[0].postimage[2 * 4]) == 0x3d000000);
	CHECK(rom_compat_be32(&stub->writes[0].postimage[3 * 4]) == 0x6108ffff);
	CHECK(rom_compat_be32(&stub->writes[0].postimage[4 * 4]) == 0x91010920);
	CHECK(rom_compat_be32(&stub->writes[0].postimage[7 * 4]) == 0x91010928);
	CHECK(rom_compat_be32(&stub->writes[0].postimage[10 * 4]) == 0x91010930);
	CHECK(strcmp(fact_named(stub, "pmdt-page-count"), "0x00010000") == 0);
	CHECK(strcmp(fact_named(stub, "pmdt-ram-last-page"), "0x0000ffff") == 0);
	CHECK(strcmp(fact_named(stub, "pmdt-sentinel-last-page"), "0x0000ffff") == 0);
	CHECK(rom_compat_be32(&stub->writes[0].postimage[30 * 4]) == 0x48011d41);
	CHECK(cap && cap->offset == 0x3123a8 && cap->writes.size() == 1);
	CHECK(rom_compat_be32(&cap->writes[0].postimage[0]) == 0x3d000001);
	CHECK(sr2 && sr2->offset == 0x314dc0 && sr2->writes.size() == 1);
	CHECK(pm && pm->offset == 0x316890 && pm->writes.size() == 16);
	CHECK(site_named(plan, "ppc68k-dispatch-tail")->writes.size() == 1);
	CHECK(strcmp(fact_named(site_named(plan, "cafpm-call-1"), "runtime-parity"),
	             "current-v02.27-shape") == 0);
	CHECK(strcmp(fact_named(stub, "runtime-parity"),
	             "current-v02.27-shape") == 0);
}

static void check_slice4_v0224_control(void)
{
	std::vector<uint8_t> rom = fixture(0x31e618, (int16_t)-0x944, 0x97e2);
	std::vector<uint8_t> container = trampoline_elf();
	const RomCompatibilityPlan plan = rom_compat_build_stage2_slice4(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(plan.complete());
	CHECK(plan.sites().size() == 45);
	CHECK(site_named(plan, "nkboot-sr-load2")->offset == 0x314da0);
	CHECK(site_named(plan, "nkboot-pm-check")->offset == 0x316480);
	CHECK(strcmp(fact_named(site_named(plan, "nkboot-pvr-secondary"), "r9-site"),
	             "0x00317a50") == 0);
	CHECK(rom_compat_be32(
		&site_named(plan, "nkboot-cafpm-stub")->writes[0].postimage[30 * 4]) ==
	      0x48010fa1);
	CHECK(rom_compat_be32(
		&site_named(plan, "nkboot-pgtb-skip-anchor")->expected_preimage[12]) ==
	      0x480035c1);
	CHECK(strcmp(fact_named(site_named(plan, "cafpm-call-1"), "runtime-parity"),
	             "prospective-derived-v02.24") == 0);
	CHECK(strcmp(fact_named(site_named(plan, "nkboot-cafpm-stub"), "runtime-parity"),
	             "prospective-derived-v02.24") == 0);
}

static void check_slice4_v0213_variants(void)
{
	std::vector<uint8_t> rom = fixture_v0213_slice1();
	std::vector<uint8_t> container = trampoline_elf_v0213();
	const RomCompatibilityPlan plan = rom_compat_build_stage2_slice4(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(!plan.complete()); /* IRQ-post and full-family coupling remain open. */
	CHECK(plan.sites().size() == 45);
	CHECK(has_error(plan, "nkboot-schema", ROM_COMPAT_SCHEMA_UNKNOWN));
	CHECK(site_named(plan, "nkboot-config-info") != NULL);
	CHECK(site_named(plan, "nkboot-sr-init")->offset == 0x31054c);
	CHECK(site_named(plan, "nkboot-pvr-primary")->offset == 0x3107ac);
	CHECK(site_named(plan, "nkboot-pvr-primary")->writes.size() == 11);
	CHECK(strcmp(fact_named(site_named(plan, "nkboot-pvr-primary"), "cpu-handler"),
	             "0x0031108c") == 0);
	CHECK(site_named(plan, "nkboot-sprg3-mq-dec")->offset == 0x3110c4);
	CHECK(strcmp(fact_named(site_named(plan, "nkboot-sprg3-mq-dec"), "dec-write"),
	             "0x003110fc") == 0);
	CHECK(site_named(plan, "nkboot-msr")->offset == 0x311108);
	CHECK(site_named(plan, "nkboot-pvr-secondary")->offset == 0x31144c);
	CHECK(strcmp(fact_named(site_named(plan, "nkboot-pvr-secondary"), "r9-site"),
	             "0x00316654") == 0);
	CHECK(site_named(plan, "nkboot-pgtb-skip-anchor")->offset == 0x3118f8);
	const RomCompatSite *cap = site_named(plan, "nkboot-page-desc-cap");
	CHECK(cap && cap->offset == 0x311b04);
	CHECK(write_at(cap, 0x311b04) != NULL);
	const RomCompatSite *sr2 = site_named(plan, "nkboot-sr-load2");
	CHECK(sr2 && sr2->offset == 0x313c1c && sr2->writes.size() == 2);
	CHECK(strcmp(fact_named(sr2, "legacy-sr-load-caller"), "0x00311ba8") == 0);
	CHECK(site_named(plan, "nkboot-pm-check")->offset == 0x315058);

	std::vector<uint8_t> bad_table = rom;
	put_be32(bad_table, 0x310f58, 0x00000020);
	const RomCompatibilityPlan table_refusal = rom_compat_build_stage2_slice4(
		&bad_table[0], bad_table.size(), &container[0], container.size());
	CHECK(has_error(table_refusal, "nkboot-pvr-primary", ROM_COMPAT_PREIMAGE));

	std::vector<uint8_t> bad_cap = rom;
	put_be32(bad_cap, 0x311b18, 0x5673f0bf);
	const RomCompatibilityPlan cap_refusal = rom_compat_build_stage2_slice4(
		&bad_cap[0], bad_cap.size(), &container[0], container.size());
	CHECK(has_error(cap_refusal, "nkboot-page-desc-cap", ROM_COMPAT_MISSING));
}

static void check_slice4_profile_controls(void)
{
	std::vector<uint8_t> rom = fixture(0x31f3b8, (int16_t)-0x964, 0x98a2);
	std::vector<uint8_t> container = trampoline_elf();

	RomCompatProfile warm;
	warm.reset_offset = 0xb4;
	const RomCompatibilityPlan warm_plan = rom_compat_build_stage2_slice4(
		&rom[0], rom.size(), &container[0], container.size(), warm);
	CHECK(warm_plan.complete());
	CHECK(rom_compat_be32(&write_at(site_named(warm_plan, "nkboot-config-info"),
	                                  0x30dfd8)->postimage[0]) == 0x500000b4);

	RomCompatProfile ram512;
	ram512.ram_size = 0x20000000;
	const RomCompatibilityPlan ram512_plan = rom_compat_build_stage2_slice4(
		&rom[0], rom.size(), &container[0], container.size(), ram512);
	CHECK(!ram512_plan.complete());
	CHECK(has_error(ram512_plan, "nkboot-profile", ROM_COMPAT_INPUT_RANGE));

	RomCompatProfile bad_reset;
	bad_reset.reset_offset = 0x30;
	const RomCompatibilityPlan bad_reset_plan = rom_compat_build_stage2_slice4(
		&rom[0], rom.size(), &container[0], container.size(), bad_reset);
	CHECK(!bad_reset_plan.complete());
	CHECK(has_error(bad_reset_plan, "nkboot-profile", ROM_COMPAT_INPUT_RANGE));

	RomCompatProfile bad_ram;
	bad_ram.ram_size = 0x1000001;
	const RomCompatibilityPlan bad_ram_plan = rom_compat_build_stage2_slice4(
		&rom[0], rom.size(), &container[0], container.size(), bad_ram);
	CHECK(has_error(bad_ram_plan, "nkboot-profile", ROM_COMPAT_INPUT_RANGE));

	RomCompatProfile short_stub;
	short_stub.cafpm_stub_reservation = 0x84;
	const RomCompatibilityPlan short_stub_plan = rom_compat_build_stage2_slice4(
		&rom[0], rom.size(), &container[0], container.size(), short_stub);
	CHECK(has_error(short_stub_plan, "nkboot-profile", ROM_COMPAT_INPUT_RANGE));

	// A 512 MiB compatibility transaction alone cannot authorize runtime scope.
	// Only the exact family and both real-Trampoline entry owners admit it;
	// main_unix separately requires effective Coherent/XLATE and guest VM off.
	std::vector<uint8_t> producer_rom = fixture_v0228();
	const std::vector<uint8_t> producer_container = trampoline_elf(0x6c08);
	RomCompatProfile producer;
	producer.ram_size = 0x20000000;
	auto producer_plan = [&](const RomCompatProfile &p, const std::vector<uint8_t> &image) {
		return rom_compat_build_stage2_slice4(image.data(), image.size(),
		        producer_container.data(), producer_container.size(), p);
	};
	CHECK(has_error(producer_plan(producer, producer_rom), "nkboot-profile", ROM_COMPAT_INPUT_RANGE));
	producer.coherent_guest_pagemap = true;
	CHECK(has_error(producer_plan(producer, producer_rom), "nkboot-profile", ROM_COMPAT_INPUT_RANGE));
	producer.trampoline_loader_gate = true;
	producer.nk_supervisor_gate = true;
	CHECK(producer_plan(producer, producer_rom).complete());
    const RomCompatibilityPlan coherent512_plan = producer_plan(producer, producer_rom);
    const RomCompatSite *coherent512_stub = site_named(coherent512_plan, "nkboot-cafpm-stub");
    CHECK(strcmp(fact_named(coherent512_stub, "pmdt-page-count"), "0x00010000") == 0);
    CHECK(strcmp(fact_named(coherent512_stub, "configured-page-count"), "0x00020000") == 0);
    CHECK(strstr(fact_named(coherent512_stub, "execution-owner"), "unused-legacy-aperture") != NULL);
    producer.trampoline_loader_gate = false;
    CHECK(has_error(producer_plan(producer, producer_rom), "nkboot-profile", ROM_COMPAT_INPUT_RANGE));
    producer.trampoline_loader_gate = true;
    producer.nk_supervisor_gate = false;
    CHECK(has_error(producer_plan(producer, producer_rom), "nkboot-profile", ROM_COMPAT_INPUT_RANGE));
    producer.nk_supervisor_gate = true;
	producer.newworld_memory_carve = false;
	CHECK(has_error(producer_plan(producer, producer_rom), "nkboot-profile", ROM_COMPAT_INPUT_RANGE));
	producer.newworld_memory_carve = true;
	CHECK(has_error(producer_plan(producer, rom), "nkboot-profile", ROM_COMPAT_INPUT_RANGE));
	producer.ram_size = 0x10000000;
	CHECK(has_error(producer_plan(producer, producer_rom), "nkboot-profile", ROM_COMPAT_INPUT_RANGE));
	producer.ram_size = 0x20000000;
	producer.experimental_128m_pmdt = true;
	CHECK(has_error(producer_plan(producer, producer_rom), "nkboot-profile", ROM_COMPAT_INPUT_RANGE));


    // Captured small-capacity banks now authorize source admission through the
    // same formula. Ordinary256 retains the legacy profile; live execution is
    // separately qualified and cannot follow from this compatibility test.
    producer.experimental_128m_pmdt = false;
    producer.ram_producer_only = true;
    auto mirror_for = [&](const RomCompatibilityPlan &p) {
        std::vector<uint8_t> result(producer_rom.begin() + 0x300000, producer_rom.end());
        for (const auto &site : p.sites()) {
            if (site.address_space != "decoded-rom") continue;
            for (const auto &w : site.writes) {
                if (w.offset >= 0x300000 && w.offset + w.postimage.size() <= 0x400000)
                    memcpy(result.data() + w.offset - 0x300000, w.postimage.data(), w.postimage.size());
            }
        }
        return result;
    };
    producer.ram_size = 0x10000000u;
    const auto canonical_plan = producer_plan(producer, producer_rom);
    auto canonical_mirror = mirror_for(canonical_plan);
    CHECK(canonical_plan.complete());
    CHECK(rom_compat_normalize_coherent_ram_mirror(canonical_mirror, canonical_plan.sites(), producer));
    const uint64_t canonical_hash = rom_compat_fnv1a64(canonical_mirror.data(), canonical_mirror.size());
    for (uint32_t capacity : {0x04000000u, 0x08000000u, 0x10000000u, 0x20000000u}) {
        producer.ram_size = capacity;
        const auto candidate = producer_plan(producer, producer_rom);
        CHECK(candidate.complete());
        const auto planned_mirror = mirror_for(candidate);
        auto normalized = planned_mirror;
        CHECK(rom_compat_normalize_coherent_ram_mirror(normalized, candidate.sites(), producer));
        CHECK(rom_compat_fnv1a64(normalized.data(), normalized.size()) == canonical_hash);
        const auto *sr = site_named(candidate, "nkboot-sr-init");
        const auto *cap = site_named(candidate, "nkboot-page-desc-cap");
        CHECK(sr && cap);
        CHECK(sr->offset == 0x3106f8u);
        CHECK(cap->offset == 0x3123a8u);
        // These fixture owners already occupy the independently measured exact
        // v02.28 positions. A moved owner must refuse even if its write recipe
        // and mirrored words are consistently moved with it.
        for (const char *owner_name : {"nkboot-sr-init", "nkboot-page-desc-cap"}) {
            auto moved_owners = candidate.sites();
            auto moved_mirror = planned_mirror;
            for (auto &owner : moved_owners) {
                if (owner.name != owner_name) continue;
                const uint32_t original = owner.offset;
                owner.offset += 0x100u;
                for (auto &write : owner.writes) {
                    if (write.offset < original ||
                        write.offset >= original + owner.expected_preimage.size()) continue;
                    write.offset += 0x100u;
                    memcpy(moved_mirror.data() + write.offset - 0x300000u,
                           write.postimage.data(), write.postimage.size());
                }
            }
            CHECK(!rom_compat_normalize_coherent_ram_mirror(moved_mirror, moved_owners, producer));
        }
        for (uint32_t offset : {sr->offset + 4, sr->offset + 12, cap->offset + 4}) {
            auto wrong = planned_mirror;
            wrong[offset - 0x300000] ^= 1;
            CHECK(!rom_compat_normalize_coherent_ram_mirror(wrong, candidate.sites(), producer));
        }
        auto unrelated = planned_mirror;
        unrelated[0x100] ^= 1;
        CHECK(rom_compat_normalize_coherent_ram_mirror(unrelated, candidate.sites(), producer));
        CHECK(rom_compat_fnv1a64(unrelated.data(), unrelated.size()) != canonical_hash);
        auto owners = candidate.sites();
        owners.push_back(*sr);
        auto duplicate = planned_mirror;
        CHECK(!rom_compat_normalize_coherent_ram_mirror(duplicate, owners, producer));
        producer.ram_producer_only = false;
        CHECK(producer_plan(producer, producer_rom).complete() == (capacity != 0x10000000u));
        producer.ram_producer_only = true;
    }
    producer.ram_size = 0x08000000u;
    producer.experimental_128m_pmdt = true;
    CHECK(has_error(producer_plan(producer, producer_rom), "nkboot-profile", ROM_COMPAT_INPUT_RANGE));
    producer.experimental_128m_pmdt = false;
    CHECK(has_error(producer_plan(producer, rom), "nkboot-profile", ROM_COMPAT_INPUT_RANGE));
    producer.ram_size = 0x06000000u;
    CHECK(has_error(producer_plan(producer, producer_rom), "nkboot-profile", ROM_COMPAT_INPUT_RANGE));

	RomCompatProfile ram128;
	ram128.ram_size = 0x08000000;
	const RomCompatibilityPlan ram128_off = rom_compat_build_stage2_slice4(
		&rom[0], rom.size(), &container[0], container.size(), ram128);
	CHECK(!ram128_off.complete());
	CHECK(has_error(ram128_off, "nkboot-profile", ROM_COMPAT_INPUT_RANGE));

	ram128.experimental_128m_pmdt = true;
	const RomCompatibilityPlan ram128_plan = rom_compat_build_stage2_slice4(
		&rom[0], rom.size(), &container[0], container.size(), ram128);
	const RomCompatSite *ram128_stub = site_named(ram128_plan, "nkboot-cafpm-stub");
	CHECK(ram128_plan.complete());
	CHECK(ram128_stub && ram128_stub->writes.size() == 1);
	CHECK(rom_compat_be32(&ram128_stub->writes[0].postimage[2 * 4]) == 0x39007fff);
	CHECK(rom_compat_be32(&ram128_stub->writes[0].postimage[3 * 4]) == 0x91010920);
	CHECK(rom_compat_be32(&ram128_stub->writes[0].postimage[4 * 4]) == 0x6108ffff);
	CHECK(rom_compat_be32(&ram128_stub->writes[0].postimage[7 * 4]) == 0x91010928);
	CHECK(rom_compat_be32(&ram128_stub->writes[0].postimage[10 * 4]) == 0x91010930);
	CHECK(rom_compat_be32(&ram128_stub->writes[0].postimage[30 * 4]) == 0x48011d41);
	CHECK(strcmp(fact_named(ram128_stub, "pmdt-page-count"), "0x00008000") == 0);
	CHECK(strcmp(fact_named(ram128_stub, "pmdt-ram-last-page"), "0x00007fff") == 0);
	CHECK(strcmp(fact_named(ram128_stub, "pmdt-sentinel-last-page"), "0x0000ffff") == 0);
	for (size_t i = 0; i < sizeof(expected_legacy_stub) / sizeof(expected_legacy_stub[0]); ++i) {
		if (i < 2 || i > 4)
			CHECK(rom_compat_be32(&ram128_stub->writes[0].postimage[i * 4]) ==
			      expected_legacy_stub[i]);
	}

	RomCompatProfile armed_256;
	armed_256.experimental_128m_pmdt = true;
	const RomCompatibilityPlan armed_256_plan = rom_compat_build_stage2_slice4(
		&rom[0], rom.size(), &container[0], container.size(), armed_256);
	CHECK(!armed_256_plan.complete());
	CHECK(has_error(armed_256_plan, "nkboot-profile", ROM_COMPAT_INPUT_RANGE));

	RomCompatProfile wrong_128_base = ram128;
	wrong_128_base.ram_base = 0x00100000;
	const RomCompatibilityPlan wrong_128_base_plan = rom_compat_build_stage2_slice4(
		&rom[0], rom.size(), &container[0], container.size(), wrong_128_base);
	CHECK(!wrong_128_base_plan.complete());
	CHECK(has_error(wrong_128_base_plan, "nkboot-profile", ROM_COMPAT_INPUT_RANGE));

	RomCompatProfile near_128 = ram128;
	near_128.ram_size = 0x07fff000;
	const RomCompatibilityPlan near_128_plan = rom_compat_build_stage2_slice4(
		&rom[0], rom.size(), &container[0], container.size(), near_128);
	CHECK(!near_128_plan.complete());
	CHECK(has_error(near_128_plan, "nkboot-profile", ROM_COMPAT_INPUT_RANGE));
	near_128.ram_size = 0x08001000;
	const RomCompatibilityPlan over_128_plan = rom_compat_build_stage2_slice4(
		&rom[0], rom.size(), &container[0], container.size(), near_128);
	CHECK(!over_128_plan.complete());
	CHECK(has_error(over_128_plan, "nkboot-profile", ROM_COMPAT_INPUT_RANGE));
}

static void check_slice4_refusals(void)
{
	std::vector<uint8_t> container = trampoline_elf();
	const std::vector<uint8_t> pristine = fixture(
		0x31f3b8, (int16_t)-0x964, 0x98a2);
	std::vector<uint8_t> rom = pristine;

	put_be32(rom, 0x30d0ac, 0x12345678);
	const RomCompatibilityPlan config = rom_compat_build_stage2_slice4(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(config, "nkboot-config-info", ROM_COMPAT_PREIMAGE));

	rom = pristine;
	put_be32(rom, 0x310004, 0x9999000c);
	const RomCompatibilityPlan version = rom_compat_build_stage2_slice4(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(version, "nkboot-sr-init", ROM_COMPAT_PREIMAGE));

	rom = pristine;
	memcpy(&rom[0x100000], &rom[0x3106f8], 16);
	const RomCompatibilityPlan sr_duplicate = rom_compat_build_stage2_slice4(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(sr_duplicate, "nkboot-sr-init", ROM_COMPAT_AMBIGUOUS));

	rom = pristine;
	memcpy(&rom[0x100000], &rom[0x3106f8], 8);
	const RomCompatibilityPlan sr_prefix_decoy = rom_compat_build_stage2_slice4(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(sr_prefix_decoy, "nkboot-sr-init", ROM_COMPAT_AMBIGUOUS));

	rom = pristine;
	put_be32(rom, 0x310100, 0x2c0c0001);
	const RomCompatibilityPlan cpu_prefix_decoy = rom_compat_build_stage2_slice4(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(cpu_prefix_decoy, "nkboot-cpu-handler", ROM_COMPAT_AMBIGUOUS));

	rom = pristine;
	put_be32(rom, 0x3124c0, 0x4800ced5);
	const RomCompatibilityPlan cafpm_literal_decoy = rom_compat_build_stage2_slice4(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(cafpm_literal_decoy, "cafpm-call-1", ROM_COMPAT_AMBIGUOUS));

	rom = pristine;
	const uint32_t dispatch_prefix[] = {0x80810648, 0x810105a4, 0x8121f69c};
	put_words(rom, 0x310100, dispatch_prefix, 3);
	const RomCompatibilityPlan dispatch_literal_decoy = rom_compat_build_stage2_slice4(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(dispatch_literal_decoy, "ppc68k-dispatch-tail", ROM_COMPAT_AMBIGUOUS));

	rom = pristine;
	put_be32(rom, 0x100000, 0x7dc000a6);
	const RomCompatibilityPlan msr_decoy = rom_compat_build_stage2_slice4(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(msr_decoy, "nkboot-msr", ROM_COMPAT_AMBIGUOUS));

	rom = pristine;
	put_be32(rom, 0x3104f8 + 6 * 4, 0x2c0c0001);
	const RomCompatibilityPlan legacy_cpu_branch = rom_compat_build_stage2_slice4(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(legacy_cpu_branch, "nkboot-pvr-primary", ROM_COMPAT_PREIMAGE));

	rom = pristine;
	const uint32_t pvr2[] = {0x7eff42a6, 0x56f7843e};
	put_words(rom, 0x3118c0, pvr2, 2);
	const RomCompatibilityPlan pvr_cardinality = rom_compat_build_stage2_slice4(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(pvr_cardinality, "nkboot-pvr-secondary", ROM_COMPAT_AMBIGUOUS));

	rom = pristine;
	const uint32_t pvr3[] = {0x7e5f42a6, 0x5652843e};
	put_words(rom, 0x3118c0, pvr3, 2);
	const RomCompatibilityPlan pvr3_present = rom_compat_build_stage2_slice4(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(pvr3_present, "nkboot-pvr3-exclusion", ROM_COMPAT_SCHEMA_UNKNOWN));

	rom = pristine;
	put_words(rom, 0x100000, pvr3, 2);
	const RomCompatibilityPlan pvr3_fallback = rom_compat_build_stage2_slice4(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(pvr3_fallback, "nkboot-pvr3-exclusion", ROM_COMPAT_SCHEMA_UNKNOWN));

	rom = pristine;
	put_be32(rom, 0x310004, 0x0224000c);
	const RomCompatibilityPlan mislabeled_schema = rom_compat_build_stage2_slice4(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(mislabeled_schema, "nkboot-schema", ROM_COMPAT_SCHEMA_UNKNOWN));

	rom = pristine;
	put_be32(rom, 0x312000, 0x480035c1);
	const RomCompatibilityPlan mixed_pgtb_schema = rom_compat_build_stage2_slice4(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(mixed_pgtb_schema, "nkboot-pgtb-skip-anchor", ROM_COMPAT_PREIMAGE));

	rom = pristine;
	put_be32(rom, 0x310004, 0x0224000c);
	const uint32_t riser_v24[] = {
		0x4800d851, 0x48000009, 0x5e6e0000, 0x7d0802a6,
		0x4800d511, 0x4800ab29, 0x4bfffb84};
	put_words(rom, 0x318000, riser_v24, 7);
	put_be32(rom, 0x312000, 0x480035c1);
	const RomCompatibilityPlan cross_version_collage = rom_compat_build_stage2_slice4(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(cross_version_collage, "nkboot-schema", ROM_COMPAT_SCHEMA_UNKNOWN));

	rom = pristine;
	std::vector<uint8_t> v28_container = trampoline_elf(0x6c08);
	const RomCompatibilityPlan mixed_trampoline_schema = rom_compat_build_stage2_slice4(
		&rom[0], rom.size(), &v28_container[0], v28_container.size());
	CHECK(has_error(mixed_trampoline_schema, "nkboot-schema", ROM_COMPAT_SCHEMA_UNKNOWN));

	rom = fixture(0x31e618, (int16_t)-0x944, 0x97e2);
	memcpy(&rom[0x314420], &pristine[0x314420], 20);
	memset(&rom[0x314440], 0, 20);
	const RomCompatibilityPlan mixed_covered_vector = rom_compat_build_stage2_slice4(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(mixed_covered_vector, "nkboot-schema", ROM_COMPAT_SCHEMA_UNKNOWN));

	rom = pristine;
	put_be32(rom, 0x311fd4, 0x60000000);
	const RomCompatibilityPlan sdr1_missing = rom_compat_build_stage2_slice4(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(sdr1_missing, "nkboot-sdr1-skip-anchor", ROM_COMPAT_MISSING));

	rom = pristine;
	const uint32_t old_sr[] = {0x7c0004ac, 0x839d0000, 0x938105e8};
	put_words(rom, 0x315000, old_sr, 3);
	const RomCompatibilityPlan sr_branch = rom_compat_build_stage2_slice4(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(sr_branch, "nkboot-sr-load-exclusion", ROM_COMPAT_SCHEMA_UNKNOWN));

	rom = pristine;
	put_be32(rom, 0x30d600, 0x12345678);
	const RomCompatibilityPlan occupied_stub = rom_compat_build_stage2_slice4(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(occupied_stub, "nkboot-cafpm-stub", ROM_COMPAT_PREIMAGE));

	rom = pristine;
	put_be32(rom, 0x3123ac, 0x810106b0);
	const RomCompatibilityPlan cap = rom_compat_build_stage2_slice4(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(cap, "nkboot-page-desc-cap", ROM_COMPAT_MISSING));

	rom = pristine;
	memcpy(&rom[0x314000], &rom[0x314dc0], 12);
	const RomCompatibilityPlan sr_load2_prefix_decoy = rom_compat_build_stage2_slice4(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(sr_load2_prefix_decoy, "nkboot-sr-load2", ROM_COMPAT_AMBIGUOUS));

	rom = pristine;
	put_be32(rom, 0x316890 + 6 * 4, 0x12345678);
	const RomCompatibilityPlan pm_pair = rom_compat_build_stage2_slice4(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(pm_pair, "nkboot-pm-check", ROM_COMPAT_SCHEMA_UNKNOWN));

	rom = pristine;
	put_be32(rom, 0x316890 + 50 * 4, 0x7e58eba6);
	put_be32(rom, 0x316890 + 52 * 4, 0x7e78eaa6);
	const RomCompatibilityPlan pm_extra = rom_compat_build_stage2_slice4(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(pm_extra, "nkboot-pm-check", ROM_COMPAT_SCHEMA_UNKNOWN));

	rom = pristine;
	const uint32_t old_jump[] = {0x7d9243a6, 0x7d5a03a6, 0x7d7b03a6};
	put_words(rom, 0x315000, old_jump, 3);
	const std::vector<uint8_t> before = rom;
	const std::vector<uint8_t> container_before = container;
	const RomCompatibilityPlan jump_branch = rom_compat_build_stage2_slice4(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(jump_branch, "nkboot-jump68k-exclusion", ROM_COMPAT_SCHEMA_UNKNOWN));
	CHECK(rom == before);
	CHECK(container == container_before);
}

static void check_slice5_pinned_control(void)
{
	std::vector<uint8_t> rom = fixture(0x31f3b8, (int16_t)-0x964, 0x98a2);
	std::vector<uint8_t> container = trampoline_elf();
	const std::vector<uint8_t> before = rom;
	const std::vector<uint8_t> container_before = container;
	const RomCompatibilityPlan plan = rom_compat_build_stage2_slice5(
		&rom[0], rom.size(), &container[0], container.size());

	CHECK(plan.complete());
	CHECK(plan.required_site_count() == 53);
	CHECK(plan.sites().size() == 53);
	CHECK(strcmp(plan.coverage(), "stage2-slice5") == 0);
	CHECK(rom == before);
	CHECK(container == container_before);

	const RomCompatSite *vector = site_named(plan, "emul-entry-vector");
	const RomCompatSite *bridge = site_named(plan, "emul-opcode-bridge");
	const RomCompatSite *start = site_named(plan, "emul-start-routine");
	const RomCompatSite *mixed = site_named(plan, "emul-mixed-mode-routine");
	const RomCompatSite *reset = site_named(plan, "emul-reset-routine");
	const RomCompatSite *fe0a = site_named(plan, "emul-fe0a-routine");
	const RomCompatSite *fe0f = site_named(plan, "emul-fe0f-routine");
	const RomCompatSite *dr = site_named(plan, "emul-dr-interrupt-return");
	CHECK(vector && vector->offset == 0x36e8c0 && vector->writes.size() == 1);
	CHECK(vector->expected_preimage.size() == 64);
	CHECK(rom_compat_be32(&vector->writes[0].postimage[0]) == 0x48001040);
	CHECK(rom_compat_be32(&vector->writes[0].postimage[4]) == 0x4800113c);
	CHECK(rom_compat_be32(&vector->writes[0].postimage[16]) == 0);
	CHECK(rom_compat_be32(&vector->writes[0].postimage[20]) == 0x4800142c);
	CHECK(bridge && bridge->offset == 0x3ff200 && bridge->writes.size() == 1);
	CHECK(bridge->expected_preimage.size() ==
	      (3 + M68K_EMUL_OP_SELECTOR_COUNT) * 8);
	CHECK(strcmp(fact_named(bridge, "build-profile"), "emulated-ppc") == 0);
	CHECK(rom_compat_be32(&bridge->writes[0].postimage[0]) == 0x18000000);
	CHECK(rom_compat_be32(&bridge->writes[0].postimage[4]) == 0x4bf66e80);
	CHECK(rom_compat_be32(&bridge->writes[0].postimage[57 * 8]) == 0x18000039);
	uint32_t last_target = 0;
	CHECK(rom_compat_branch_target(
		rom_compat_be32(&bridge->writes[0].postimage[57 * 8 + 4]),
		0x3ff200 + 57 * 8 + 4, &last_target));
	CHECK(last_target == 0x366084);
	CHECK(start && start->offset == 0x36f900 && start->reservation_size == 108);
	CHECK(mixed && mixed->offset == 0x36fa00);
	CHECK(reset && reset->offset == 0x36fb00);
	CHECK(fe0a && fe0a->offset == 0x36fc00);
	CHECK(fe0f && fe0f->offset == 0x36fd00);
	CHECK(start->writes[0].postimage.size() == 108);
	CHECK(rom_compat_be32(&start->writes[0].postimage[17 * 4]) == 0x80e10660);
	CHECK(rom_compat_be32(&reset->writes[0].postimage[17 * 4]) == 0x80e10660);
	CHECK(strcmp(fact_named(reset, "flags-source"), "legacy-kdp-plus-0x660") == 0);
	CHECK(rom_compat_be32(&start->writes[0].postimage[20 * 4]) == 0x814105f0);
	CHECK(rom_compat_be32(&mixed->writes[0].postimage[20 * 4]) == 0x814105f4);
	CHECK(rom_compat_be32(&reset->writes[0].postimage[20 * 4]) == 0x814105f8);
	CHECK(rom_compat_be32(&fe0a->writes[0].postimage[20 * 4]) == 0x814105fc);
	CHECK(rom_compat_be32(&fe0f->writes[0].postimage[20 * 4]) == 0x81410604);
	CHECK(dr && dr->offset == 0x377840 && dr->writes.empty());
	CHECK(strcmp(fact_named(dr, "operation"), "validated-no-write") == 0);
}

static void check_slice5_v0224_and_native_controls(void)
{
	std::vector<uint8_t> rom = fixture(0x31e618, (int16_t)-0x944, 0x97e2);
	std::vector<uint8_t> container = trampoline_elf();
	const RomCompatibilityPlan v24 = rom_compat_build_stage2_slice5(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(v24.complete());
	CHECK(v24.sites().size() == 53);
	CHECK(site_named(v24, "emul-entry-vector")->offset == 0x36e8c0);

	RomCompatProfile native;
	native.emulated_ppc = false;
	const RomCompatibilityPlan native_plan = rom_compat_build_stage2_slice5(
		&rom[0], rom.size(), &container[0], container.size(), native);
	CHECK(native_plan.complete());
	const RomCompatSite *bridge = site_named(native_plan, "emul-opcode-bridge");
	CHECK(bridge && bridge->writes.size() == 2);
	CHECK(strcmp(fact_named(bridge, "build-profile"), "native-ppc") == 0);
	CHECK(rom_compat_be32(&bridge->writes[0].postimage[0]) == 0x80002824);
	CHECK(rom_compat_be32(&bridge->writes[0].postimage[16]) == 0x00dead00);
	CHECK(rom_compat_be32(&bridge->writes[0].postimage[20]) == 0x00beef00);
	CHECK(bridge->writes[1].offset == 0x36f800);
	CHECK(rom_compat_be32(&bridge->writes[1].postimage[8]) == 0x8000282c);
}

static void check_slice5_v0213_variants(void)
{
	std::vector<uint8_t> rom = fixture_v0213_slice1();
	std::vector<uint8_t> container = trampoline_elf_v0213();
	const RomCompatibilityPlan plan = rom_compat_build_stage2_slice5(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(!plan.complete()); /* Full-family coupling/IRQ remain open. */
	CHECK(plan.sites().size() == 53);
	const RomCompatSite *vector = site_named(plan, "emul-entry-vector");
	const RomCompatSite *bridge = site_named(plan, "emul-opcode-bridge");
	const RomCompatSite *start = site_named(plan, "emul-start-routine");
	const RomCompatSite *reset = site_named(plan, "emul-reset-routine");
	const RomCompatSite *fe0a = site_named(plan, "emul-fe0a-routine");
	CHECK(vector && rom_compat_be32(&vector->expected_preimage[14 * 4]) == 0x0fff000e);
	CHECK(bridge && bridge->offset == 0x3ff200);
	CHECK(start && reset && fe0a);
	CHECK(rom_compat_be32(&start->writes[0].postimage[17 * 4]) == 0x80e10660);
	CHECK(rom_compat_be32(&reset->writes[0].postimage[17 * 4]) == 0x80e1fff0);
	CHECK(rom_compat_be32(&fe0a->writes[0].postimage[17 * 4]) == 0x80e10660);
	CHECK(strcmp(fact_named(reset, "flags-source"), "v2-ewa-minus-0x10") == 0);

	std::vector<uint8_t> mixed_vector = rom;
	put_be32(mixed_vector, 0x36e8c0 + 14 * 4, 0x0fff000d);
	const RomCompatibilityPlan vector_refusal = rom_compat_build_stage2_slice5(
		&mixed_vector[0], mixed_vector.size(), &container[0], container.size());
	CHECK(has_error(vector_refusal, "emul-entry-vector", ROM_COMPAT_PREIMAGE));

	std::vector<uint8_t> mixed_bridge = rom;
	put_be32(mixed_bridge, 0x3ff204, make_b_word(0x3ff204, 0x36d760));
	const RomCompatibilityPlan bridge_refusal = rom_compat_build_stage2_slice5(
		&mixed_bridge[0], mixed_bridge.size(), &container[0], container.size());
	CHECK(has_error(bridge_refusal, "emul-opcode-bridge", ROM_COMPAT_PREIMAGE));
}

static void check_slice5_refusals(void)
{
	std::vector<uint8_t> rom = fixture(0x31f3b8, (int16_t)-0x964, 0x98a2);
	std::vector<uint8_t> container = trampoline_elf();
	const std::vector<uint8_t> pristine = rom;

	put_be32(rom, 0x36e8c0 + 15 * 4, 0x0fff0010);
	const RomCompatibilityPlan vector_tail = rom_compat_build_stage2_slice5(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(!vector_tail.complete());
	CHECK(has_error(vector_tail, "emul-entry-vector", ROM_COMPAT_PREIMAGE));

	rom = pristine;
	memcpy(&rom[0x100000], &rom[0x36e8c0], 12);
	const RomCompatibilityPlan vector_decoy = rom_compat_build_stage2_slice5(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(vector_decoy, "emul-entry-vector", ROM_COMPAT_AMBIGUOUS));

	rom = pristine;
	memcpy(&rom[0x100000], &rom[0x36e8c0], 64);
	put_be32(rom, 0x36e8c0, 0);
	const RomCompatibilityPlan vector_replacement = rom_compat_build_stage2_slice5(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(!vector_replacement.complete());
	CHECK(has_error(vector_replacement, "emul-entry-vector", ROM_COMPAT_PREIMAGE));

	rom = pristine;
	put_be32(rom, 0x3ff200 + 17 * 8 + 4, 0x4bf6e000);
	const RomCompatibilityPlan bridge_target = rom_compat_build_stage2_slice5(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(bridge_target, "emul-opcode-bridge", ROM_COMPAT_PREIMAGE));

	rom = pristine;
	put_be32(rom, 0x3ff204, 0x4182e55c); /* Wrong conditional-branch schema. */
	const RomCompatibilityPlan bridge_conditional = rom_compat_build_stage2_slice5(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(bridge_conditional, "emul-opcode-bridge", ROM_COMPAT_PREIMAGE));

	rom = pristine;
	put_be32(rom, 0x36fc00 + 26 * 4, 0);
	const RomCompatibilityPlan routine_tail = rom_compat_build_stage2_slice5(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(routine_tail, "emul-fe0a-routine", ROM_COMPAT_PREIMAGE));

	rom = pristine;
	put_be32(rom, 0x370100, 0x4ca80020);
	const RomCompatibilityPlan dr_decoy = rom_compat_build_stage2_slice5(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(dr_decoy, "emul-dr-interrupt-return", ROM_COMPAT_SCHEMA_UNKNOWN));

	rom = pristine;
	memcpy(&rom[0x370100], &rom[0x377840], 32);
	put_be32(rom, 0x377840, 0x60000000);
	const RomCompatibilityPlan dr_replacement = rom_compat_build_stage2_slice5(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(!dr_replacement.complete());
	CHECK(has_error(dr_replacement, "emul-dr-interrupt-return",
	                ROM_COMPAT_SCHEMA_UNKNOWN));

	rom = pristine;
	put_be32(rom, 0x377844, 0x48000004);
	const RomCompatibilityPlan dr_branch = rom_compat_build_stage2_slice5(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(dr_branch, "emul-dr-interrupt-return", ROM_COMPAT_SCHEMA_UNKNOWN));

	rom = pristine;
	put_be32(rom, 0x377840, 0x60000000);
	const std::vector<uint8_t> before = rom;
	const std::vector<uint8_t> container_before = container;
	const RomCompatibilityPlan dr_missing = rom_compat_build_stage2_slice5(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(dr_missing, "emul-dr-interrupt-return", ROM_COMPAT_MISSING));
	CHECK(rom == before);
	CHECK(container == container_before);

	RomCompatProfile native;
	native.emulated_ppc = false;
	rom = pristine;
	put_be32(rom, 0x36f800 + 16, 0);
	const RomCompatibilityPlan native_helper = rom_compat_build_stage2_slice5(
		&rom[0], rom.size(), &container[0], container.size(), native);
	CHECK(has_error(native_helper, "emul-opcode-bridge", ROM_COMPAT_PREIMAGE));
}

static void check_slice6_pinned_control(void)
{
	CHECK(RomCompatProfile().ram_base == 0);
	CHECK(rom_compat_system_zone_base(0) == 0x40000);
	std::vector<uint8_t> rom = fixture(0x31f3b8, (int16_t)-0x964, 0x98a2);
	std::vector<uint8_t> container = trampoline_elf();
	const std::vector<uint8_t> before = rom;
	const std::vector<uint8_t> container_before = container;
	const RomCompatibilityPlan plan = rom_compat_build_stage2_slice6(
		&rom[0], rom.size(), &container[0], container.size());

	CHECK(plan.complete());
	CHECK(plan.required_site_count() == 88);
	CHECK(plan.sites().size() == 88);
	CHECK(strcmp(plan.coverage(), "stage2-slice6") == 0);
	CHECK(rom == before);
	CHECK(container == container_before);

	const RomCompatSite *profile = site_named(plan, "patch68k-default-profile");
	const RomCompatSite *univ = site_named(plan, "patch68k-universal-info");
	const RomCompatSite *addr = site_named(plan, "address-map-patch-space");
	const RomCompatSite *run = site_named(plan, "patch68k-run-diags");
	const RomCompatSite *jump = site_named(plan, "patch68k-jump-tables");
	const RomCompatSite *scsi = site_named(plan, "patch68k-scsi-manager");
	const RomCompatSite *check = site_named(plan, "patch68k-check-load");
	const RomCompatSite *check_space = site_named(plan, "check-load-patch-space");
	const RomCompatSite *adb = site_named(plan, "patch68k-adb-op");
	const RomCompatSite *tm = site_named(plan, "patch68k-time-manager-traps");
	const RomCompatSite *tm_space = site_named(plan, "time-manager-patch-space");
	const RomCompatSite *scrap = site_named(plan, "patch68k-scrap-traps");
	const RomCompatSite *zero = site_named(plan, "zero-scrap-patch-space");
	const RomCompatSite *put = site_named(plan, "put-scrap-patch-space");
	const RomCompatSite *get = site_named(plan, "get-scrap-patch-space");
	CHECK(profile && strcmp(fact_named(profile, "schema"), "v02.27") == 0);
	CHECK(profile && strcmp(fact_named(profile, "lenient-search"), "required") == 0);
	CHECK(univ && univ->offset == 0xe184 && univ->writes.size() == 9);
	CHECK(rom_compat_be32(&write_at(univ, 0xe184)->postimage[0]) == 0x2eefbc);
	CHECK(rom_compat_be32(&write_at(univ, 0xe1a0)->postimage[0]) == 0x40000000);
	CHECK(addr && addr->writes.size() == 1 && addr->writes[0].postimage.size() == 0x128);
	CHECK(rom_compat_be32(&addr->writes[0].postimage[0]) == 0x0300001c);
	CHECK(rom_compat_be32(&addr->writes[0].postimage[40]) == 0xffc00000);
	CHECK(run && run->offset == 0xd6 && run->writes.size() == 1);
	CHECK(rom_compat_be32(&run->writes[0].postimage[2]) == 0x0fbfffe4);
	CHECK(jump && jump->offset == 0x5130 && jump->writes.size() == 1521);
	CHECK(strcmp(fact_named(jump, "groups"), "19") == 0);
	CHECK(strcmp(fact_named(jump, "relocations"), "1521") == 0);
	CHECK(rom_compat_be32(&jump->writes[0].postimage[0]) == 0x50000000);
	CHECK(scsi && scsi->offset == 0x18e30 && scsi->writes.size() == 2);
	CHECK(rom_compat_be16(&scsi->writes[0].postimage[18]) ==
	      rom_compat_emul_opcode(M68K_EMUL_SELECTOR_SCSI_ATOMIC));
	CHECK(rom_compat_be16(&scsi->writes[0].postimage[22]) ==
	      rom_compat_emul_opcode(M68K_EMUL_SELECTOR_SCSI_DISPATCH));
	const RomCompatSite *scsi_vars = site_named(plan, "patch68k-scsi-vars");
	CHECK(scsi_vars && scsi_vars->writes.size() == 2);
	CHECK(rom_compat_be32(&scsi_vars->writes[1].postimage[0]) == 0x70014e75);
	CHECK(check && check->writes.size() == 1);
	CHECK(rom_compat_be32(&check->writes[0].postimage[2]) == 0x502fcf00);
	CHECK(check_space && check_space->writes.size() == 1);
	CHECK(rom_compat_be16(&check_space->writes[0].postimage[8]) ==
	      rom_compat_emul_opcode(M68K_EMUL_SELECTOR_CHECKLOAD));
	CHECK(adb && adb->offset == 0x2b3fc && adb->writes[0].postimage.size() == 54);
	CHECK(rom_compat_be16(&adb->writes[0].postimage[6]) ==
	      rom_compat_emul_opcode(M68K_EMUL_SELECTOR_ADBOP));
	CHECK(tm && tm->writes.size() == 4);
	CHECK(tm_space && tm_space->writes.size() == 1 && tm_space->writes[0].postimage.size() == 44);
	CHECK(rom_compat_be16(&tm_space->writes[0].postimage[0]) ==
	      rom_compat_emul_opcode(M68K_EMUL_SELECTOR_INSTIME));
	CHECK(scrap && scrap->writes.size() == 3);
	CHECK(zero && zero->writes.size() == 1);
	CHECK(put && put->writes.size() == 1);
	CHECK(get && get->writes.size() == 1);
	CHECK(rom_compat_be16(&zero->writes[0].postimage[0]) ==
	      rom_compat_emul_opcode(M68K_EMUL_SELECTOR_ZERO_SCRAP));
	CHECK(rom_compat_be16(&put->writes[0].postimage[0]) ==
	      rom_compat_emul_opcode(M68K_EMUL_SELECTOR_PUT_SCRAP));
	/* #3741: GetScrap owns the relocated staged-import replay stub. Pin its
	 * home, size, the six EmulOp words, the guest traps it calls, the tail JMP
	 * to the ROM routine and the trap-table redirect, so a moved or re-encoded
	 * stub turns this red. Behaviour is modelled in test_scrap_import_stub.cpp. */
	CHECK(get->offset == 0x2fd000 && get->reservation_size == 0xa0);
	CHECK(get->writes[0].offset == 0x2fd000 && get->writes[0].postimage.size() == 0xa0);
	{
		const std::vector<uint8_t> &g = get->writes[0].postimage;
		CHECK(rom_compat_be32(&g[0]) == 0x48e7e0c0);          // movem.l d0-d2/a0-a1,-(sp)
		for (size_t k = 0; k < 6; ++k)
			CHECK(rom_compat_be16(&g[kScrapImportEmulOpOffsets[k]]) ==
			      rom_compat_emul_opcode(M68K_EMUL_SELECTOR_GET_SCRAP));
		CHECK(rom_compat_be16(&g[0x20]) == 0xa8b5);            // _ScriptUtil (smSysScript)
		CHECK(rom_compat_be16(&g[0x2e]) == 0xa8b5);            // _ScriptUtil (smRegionCode)
		CHECK(rom_compat_be16(&g[0x40]) == 0xa9fc);            // _ZeroScrap
		CHECK(rom_compat_be16(&g[0x54]) == 0xa71e);            // _NewPtrSysClear
		CHECK(rom_compat_be16(&g[0x72]) == 0xa9fe);            // _PutScrap
		CHECK(rom_compat_be16(&g[0x86]) == 0xa01f);            // _DisposePtr
		CHECK(rom_compat_be32(&g[0x94]) == 0x4cdf0307);        // movem.l (sp)+,...
		CHECK(rom_compat_be16(&g[0x98]) == 0x4ef9);
		uint32_t entry = 0, routine = 0;
		CHECK(rom_compat_trap_entry(&rom[0], rom.size(), 0xa9fd, &entry, &routine));
		CHECK(rom_compat_be32(&g[0x9a]) == 0x50000000u + routine);
		bool redirected = false;
		for (size_t k = 0; k < scrap->writes.size(); ++k)
			redirected = redirected || (scrap->writes[k].offset == entry &&
			    rom_compat_be32(&scrap->writes[k].postimage[0]) == 0x2fd000);
		CHECK(redirected);
		CHECK(g == ScrapImportStubBytes(
			rom_compat_emul_opcode(M68K_EMUL_SELECTOR_GET_SCRAP), 0x50000000u + routine));
	}
	CHECK(site_named(plan, "patch68k-via-init-policy")->writes.empty());
	CHECK(site_named(plan, "patch68k-nvram-policy")->writes.empty());
	CHECK(site_named(plan, "patch68k-driver-install-policy")->writes.empty());
	CHECK(site_named(plan, "patch68k-via-interrupt-policy")->writes.empty());
}

static void check_slice6_v0224_control(void)
{
	std::vector<uint8_t> rom = fixture(0x31e618, (int16_t)-0x944, 0x97e2);
	std::vector<uint8_t> container = trampoline_elf();
	const RomCompatibilityPlan plan = rom_compat_build_stage2_slice6(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(plan.complete());
	CHECK(plan.sites().size() == 88);
	CHECK(strcmp(fact_named(site_named(plan, "patch68k-default-profile"), "schema"),
	             "v02.24") == 0);
	CHECK(site_named(plan, "patch68k-universal-info")->offset == 0xe0b4);
	CHECK(site_named(plan, "patch68k-jump-tables")->offset == 0x5070);
	CHECK(site_named(plan, "patch68k-hpchk")->offset == 0x16c114);
	CHECK(site_named(plan, "patch68k-adb-op")->offset == 0x2b32c);
	CHECK(site_named(plan, "patch68k-poweroff")->offset == 0xe508);
	CHECK(site_named(plan, "patch68k-idle-time")->offset == 0xbbf0);
}

static void check_slice6_v0228_control(void)
{
	std::vector<uint8_t> rom = fixture_v0228();
	std::vector<uint8_t> container = trampoline_elf(0x6c08);
	const std::vector<uint8_t> before = rom;
	const std::vector<uint8_t> container_before = container;
	const RomCompatibilityPlan plan = rom_compat_build_stage2_slice6(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(plan.complete());
	CHECK(plan.sites().size() == 88);
	CHECK(strcmp(fact_named(site_named(plan, "patch68k-default-profile"), "schema"),
	             "v02.28") == 0);
	CHECK(site_named(plan, "patch68k-hpchk")->offset == 0x16cb44);
	CHECK(site_named(plan, "patch68k-adb-op")->offset == 0x2b3fc);
	CHECK(rom == before);
	CHECK(container == container_before);
}

static void check_slice6_v0227_881_and_v0228_adb_refusal(void)
{
	/* Positive: ROM 8.8.1 pairs the v02.27 NanoKernel with adb-native-completion=0x97e2. */
	std::vector<uint8_t> rom_881 = fixture(0x31f3b8, (int16_t)-0x964, 0x97e2);
	std::vector<uint8_t> container_27 = trampoline_elf();
	const RomCompatibilityPlan plan_881 = rom_compat_build_stage2_slice6(
		&rom_881[0], rom_881.size(), &container_27[0], container_27.size());
	CHECK(plan_881.complete());
	CHECK(plan_881.sites().size() == 88);
	CHECK(site_named(plan_881, "adb-native-completion")->offset == 0x97e2);
	CHECK(strcmp(fact_named(site_named(plan_881, "patch68k-default-profile"), "schema"),
	             "v02.27") == 0);

	/* Negative: v02.28 must remain pinned to adb-native-completion=0x98a2. */
	std::vector<uint8_t> rom_28_moved = fixture_v0228();
	memcpy(&rom_28_moved[0x97e2], &rom_28_moved[0x98a2], 10);
	memset(&rom_28_moved[0x98a2], 0, 10);
	std::vector<uint8_t> container_28 = trampoline_elf(0x6c08);
	const RomCompatibilityPlan plan_28_moved = rom_compat_build_stage2_slice6(
		&rom_28_moved[0], rom_28_moved.size(), &container_28[0], container_28.size());
	CHECK(!plan_28_moved.complete());
}

static void check_slice6_refusals(void)
{
	std::vector<uint8_t> rom = fixture(0x31f3b8, (int16_t)-0x964, 0x98a2);
	std::vector<uint8_t> container = trampoline_elf();
	const std::vector<uint8_t> pristine = rom;

	RomCompatProfile light;
	light.heavy_newworld_identity = false;
	const RomCompatibilityPlan wrong_profile = rom_compat_build_stage2_slice6(
		&rom[0], rom.size(), &container[0], container.size(), light);
	CHECK(!wrong_profile.complete());
	CHECK(has_error(wrong_profile, "patch68k-default-profile", ROM_COMPAT_SCHEMA_UNKNOWN));

	RomCompatProfile moved_ram;
	moved_ram.ram_base = 0x20000000;
	const RomCompatibilityPlan wrong_ram = rom_compat_build_stage2_slice6(
		&rom[0], rom.size(), &container[0], container.size(), moved_ram);
	CHECK(has_error(wrong_ram, "patch68k-default-profile", ROM_COMPAT_SCHEMA_UNKNOWN));

	// The obsolete default remains unsupported: fix the caller, not the guard.
	moved_ram.ram_base = 0x10000000;
	const RomCompatibilityPlan old_ram = rom_compat_build_stage2_slice6(
		&rom[0], rom.size(), &container[0], container.size(), moved_ram);
	CHECK(!old_ram.complete());
	CHECK(has_error(old_ram, "patch68k-default-profile", ROM_COMPAT_SCHEMA_UNKNOWN));

	RomCompatProfile ram128;
	ram128.ram_size = 0x08000000;
	const RomCompatibilityPlan ram128_off = rom_compat_build_stage2_slice6(
		&rom[0], rom.size(), &container[0], container.size(), ram128);
	CHECK(!ram128_off.complete());
	CHECK(has_error(ram128_off, "patch68k-default-profile", ROM_COMPAT_SCHEMA_UNKNOWN));
	ram128.experimental_128m_pmdt = true;
	const RomCompatibilityPlan ram128_plan = rom_compat_build_stage2_slice6(
		&rom[0], rom.size(), &container[0], container.size(), ram128);
	const RomCompatSite *ram128_profile = site_named(ram128_plan, "patch68k-default-profile");
	const RomCompatSite *ram128_run = site_named(ram128_plan, "patch68k-run-diags");
	CHECK(ram128_plan.complete());
	CHECK(strcmp(fact_named(ram128_profile, "RAMSize"), "0x08000000") == 0);
	CHECK(rom_compat_be32(&ram128_run->writes[0].postimage[2]) == 0x07bfffe4);

	/* #1665: the lea follows the profile's reserve, not a literal 4 MiB.  0x5dd000 is
	 * the NK-consistent reserve (top 0x0fa23000 = the live NK UsableMemorySize). */
	RomCompatProfile nk_top;
	nk_top.newworld_nk_reserve_bytes = 0x005dd000;
	const RomCompatibilityPlan nk_top_plan = rom_compat_build_stage2_slice6(
		&rom[0], rom.size(), &container[0], container.size(), nk_top);
	const RomCompatSite *nk_top_run = site_named(nk_top_plan, "patch68k-run-diags");
	CHECK(nk_top_plan.complete());
	CHECK(nk_top_run && rom_compat_be32(&nk_top_run->writes[0].postimage[2]) == 0x0fa22fe4);
	CHECK(nk_top_run && strcmp(fact_named(nk_top_run, "usable-top"), "0x0fa23000") == 0);
	CHECK(!rom_compat_profiles_equal(nk_top, RomCompatProfile()));
	CHECK(ram128_plan.expected_high_memory_mirror_fnv1a64() != 0);

	RomCompatProfile armed_256;
	armed_256.experimental_128m_pmdt = true;
	const RomCompatibilityPlan armed_256_plan = rom_compat_build_stage2_slice6(
		&rom[0], rom.size(), &container[0], container.size(), armed_256);
	CHECK(!armed_256_plan.complete());
	CHECK(has_error(armed_256_plan, "patch68k-default-profile", ROM_COMPAT_SCHEMA_UNKNOWN));

	RomCompatProfile strict_search;
	strict_search.lenient_patch_search = false;
	const RomCompatibilityPlan wrong_search_mode = rom_compat_build_stage2_slice6(
		&rom[0], rom.size(), &container[0], container.size(), strict_search);
	CHECK(!wrong_search_mode.complete());
	CHECK(has_error(wrong_search_mode, "patch68k-default-profile", ROM_COMPAT_SCHEMA_UNKNOWN));

	static const char *const slice6_owners[] = {
		"check-load-patch-space", "zero-scrap-patch-space",
		"put-scrap-patch-space", "get-scrap-patch-space",
		"address-map-patch-space", "time-manager-patch-space"
	};
	for (size_t i = 0; i < sizeof(slice6_owners) / sizeof(slice6_owners[0]); ++i) {
		RomCompatProfile moved_owner;
		moved_owner.active_allocations[i].offset = 0x2fe000 + (uint32_t)i * 0x200;
		const RomCompatibilityPlan wrong_owner = rom_compat_build_stage2_slice6(
			&rom[0], rom.size(), &container[0], container.size(), moved_owner);
		CHECK(!wrong_owner.complete());
		CHECK(has_error(wrong_owner, "patch68k-default-profile", ROM_COMPAT_SCHEMA_UNKNOWN));
		CHECK(has_error(wrong_owner, slice6_owners[i], ROM_COMPAT_INPUT_RANGE));
	}

	rom = pristine;
	rom[0x2b3fc + 53] ^= 1;
	const RomCompatibilityPlan changed_adb_body = rom_compat_build_stage2_slice6(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(changed_adb_body, "patch68k-adb-op", ROM_COMPAT_PREIMAGE));

	rom = pristine;
	rom[0x18e30 + 35] ^= 1;
	const RomCompatibilityPlan changed_scsi_body = rom_compat_build_stage2_slice6(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(changed_scsi_body, "patch68k-scsi-manager", ROM_COMPAT_PREIMAGE));

	rom = pristine;
	put_be32(rom, 0xa8ed0 + 0x123 * 4, 0x2b3fc + 2);
	const RomCompatibilityPlan aliased_adb_body = rom_compat_build_stage2_slice6(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(aliased_adb_body, "patch68k-adb-op", ROM_COMPAT_AMBIGUOUS));

	rom = pristine;
	put_be32(rom, 0x5140 + 100 * 4, 0x12345678);
	const RomCompatibilityPlan broken_jump = rom_compat_build_stage2_slice6(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(broken_jump, "patch68k-jump-tables", ROM_COMPAT_SCHEMA_UNKNOWN));

	rom = pristine;
	static const uint8_t powermac_id[] = {0x45,0xf9,0x5f,0xff,0xff,0xfc,0x20,0x12,0x72,0x00};
	put_bytes(rom, 0x10000, powermac_id, sizeof(powermac_id));
	const RomCompatibilityPlan unexpected_branch = rom_compat_build_stage2_slice6(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(unexpected_branch, "patch68k-expected-absence", ROM_COMPAT_SCHEMA_UNKNOWN));

	rom = pristine;
	const uint32_t head = rom_compat_be32(&rom[0x1a]);
	const uint32_t rec1 = rom_compat_be32(&rom[head]) + 8;
	put_be32(rom, rec1, rec1 - 8);
	const RomCompatibilityPlan resource_cycle = rom_compat_build_stage2_slice6(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(resource_cycle, "patch68k-sony-driver-policy", ROM_COMPAT_SCHEMA_UNKNOWN));

	rom = pristine;
	const uint32_t trap_base = rom_compat_be32(&rom[0x22]);
	put_be32(rom, trap_base + 0x1000 + 4 * 0x58, 0x1234);
	const RomCompatibilityPlan occupied_tm = rom_compat_build_stage2_slice6(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(occupied_tm, "patch68k-time-manager-traps", ROM_COMPAT_SCHEMA_UNKNOWN));

	rom = pristine;
	put_be16(rom, 0x262 + 28, 0x61ff);
	put_be16(rom, 0x262 + 34, 0x61ff);
	const RomCompatibilityPlan legacy_tm_shape = rom_compat_build_stage2_slice6(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(legacy_tm_shape, "patch68k-time-task-policy", ROM_COMPAT_SCHEMA_UNKNOWN));

	rom = pristine;
	put_be16(rom, 0xbcc4, 0x2078);
	const std::vector<uint8_t> before = rom;
	const std::vector<uint8_t> container_before = container;
	const RomCompatibilityPlan changed_idle = rom_compat_build_stage2_slice6(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(has_error(changed_idle, "patch68k-idle-time", ROM_COMPAT_PREIMAGE));
	CHECK(rom == before);
	CHECK(container == container_before);
}


/* #980 selection-policy controls.  Each locator declares HOW it may be
 * selected; these prove the declared policy is what decides, and that a
 * derivation never buys coverage by dropping a refusal. */
static void check_selection_policy_controls(void)
{
	std::vector<uint8_t> container = trampoline_elf();
	const std::vector<uint8_t> pristine = fixture(0x31f3b8, (int16_t)-0x964, 0x98a2);

	/* IMAGE_UNIQUE: `patch68k-shutdown` resolves through production's
	 * whole-image fallback in every family (its declared window holds no
	 * match), so its signature's image-wide uniqueness is what makes the
	 * selection safe.  Plant a second copy and the site must REFUSE rather
	 * than follow production's first hit. */
	{
		std::vector<uint8_t> rom = pristine;
		const RomCompatibilityPlan base = rom_compat_build_stage2_slice6(
			&rom[0], rom.size(), &container[0], container.size());
		const RomCompatSite *before = site_named(base, "patch68k-shutdown");
		CHECK(before != NULL);
		/* Relocate the signature (with the preceding bsr.l it validates) so
		 * the per-family cross-check no longer matches and the declared policy
		 * is what decides.  One copy is DERIVED at the new offset... */
		std::vector<uint8_t> moved = rom;
		put_bytes(moved, 0x2f000, &rom[before->offset], 22);
		memset(&moved[before->offset + 8], 0, 14);
		const RomCompatibilityPlan derived = rom_compat_build_stage2_slice6(
			&moved[0], moved.size(), &container[0], container.size());
		const RomCompatSite *after = site_named(derived, "patch68k-shutdown");
		CHECK(after != NULL && after->offset == 0x2f000);
		CHECK(!has_error(derived, "patch68k-shutdown", ROM_COMPAT_AMBIGUOUS));

		/* ...and a SECOND copy makes the image-wide selection ambiguous, so the
		 * site must refuse rather than follow production's first hit. */
		std::vector<uint8_t> twice = moved;
		put_bytes(twice, 0x2f100, &moved[0x2f000], 22);
		const RomCompatibilityPlan ambiguous = rom_compat_build_stage2_slice6(
			&twice[0], twice.size(), &container[0], container.size());
		CHECK(!ambiguous.complete());
		CHECK(has_error(ambiguous, "patch68k-shutdown", ROM_COMPAT_AMBIGUOUS));
		CHECK(site_named(ambiguous, "patch68k-shutdown") == NULL);
	}

	/* WINDOW_UNIQUE is the guard that refuses the `cafpm-call-1` HAZARD SHAPE:
	 * a signature whose only match lies OUTSIDE its declared window, where a
	 * live mutator would write into unrelated 68k ROM.  Uniqueness alone would
	 * accept it.  `patch68k-boot-stack-policy` is the locator that declares
	 * this policy, so move its in-window match out of the window and leave
	 * exactly one copy behind. */
	{
		std::vector<uint8_t> rom = pristine;
		const RomCompatibilityPlan base = rom_compat_build_stage2_slice6(
			&rom[0], rom.size(), &container[0], container.size());
		const RomCompatSite *before = site_named(base, "patch68k-boot-stack-policy");
		CHECK(before != NULL);
		std::vector<uint8_t> moved = rom;
		put_bytes(moved, 0x2f200, &rom[before->offset], 6);
		memset(&moved[before->offset], 0, 6);
		const RomCompatibilityPlan refused = rom_compat_build_stage2_slice6(
			&moved[0], moved.size(), &container[0], container.size());
		CHECK(!refused.complete());
		CHECK(has_error(refused, "patch68k-boot-stack-policy", ROM_COMPAT_AMBIGUOUS));
		CHECK(site_named(refused, "patch68k-boot-stack-policy") == NULL);
	}

	/* PRODUCTION_FIRST: a signature too weak to select anything.  Moving the
	 * pinned RESET must refuse; nothing may be derived from a bare 4e70. */
	{
		std::vector<uint8_t> rom = pristine;
		const RomCompatibilityPlan base = rom_compat_build_stage2_slice6(
			&rom[0], rom.size(), &container[0], container.size());
		const RomCompatSite *before = site_named(base, "patch68k-reset");
		CHECK(before != NULL);
		std::vector<uint8_t> moved = rom;
		put_be16(moved, before->offset, 0x4e71);
		put_be16(moved, before->offset + 4, 0x4e70);
		const RomCompatibilityPlan refused = rom_compat_build_stage2_slice6(
			&moved[0], moved.size(), &container[0], container.size());
		CHECK(!refused.complete());
		CHECK(has_error(refused, "patch68k-reset", ROM_COMPAT_SCHEMA_UNKNOWN));
		CHECK(site_named(refused, "patch68k-reset") == NULL);
	}

	/* The live `cafpm-call-1` hazard itself: production's mutating search for
	 * the CAFPM redirect literal is window-bounded, so planting that literal
	 * outside the NanoKernel window must NOT steer the plan there. */
	{
		std::vector<uint8_t> rom = pristine;
		static const uint8_t cafpm1[] = {0x48, 0x00, 0xce, 0xd5};
		const RomCompatibilityPlan base = rom_compat_build_stage2_slice6(
			&rom[0], rom.size(), &container[0], container.size());
		const RomCompatSite *before = site_named(base, "cafpm-call-1");
		CHECK(before != NULL);
		std::vector<uint8_t> decoy = rom;
		put_bytes(decoy, 0x11d050, cafpm1, sizeof(cafpm1));
		const RomCompatibilityPlan planted = rom_compat_build_stage2_slice6(
			&decoy[0], decoy.size(), &container[0], container.size());
		const RomCompatSite *after = site_named(planted, "cafpm-call-1");
		CHECK(after != NULL && after->offset == before->offset);
		CHECK(after->offset != 0x11d050);
		CHECK(!has_error(planted, "cafpm-call-1", ROM_COMPAT_AMBIGUOUS));
	}

	/* `patch68k-ext-cache` is selected by CORROBORATION, not uniqueness: its
	 * four-byte signature has many image-wide hits, so the site is the one
	 * candidate whose two PC-relative words resolve to the measured cache
	 * prologues.  Break that corroboration and the site must refuse. */
	{
		std::vector<uint8_t> rom = pristine;
		const RomCompatibilityPlan base = rom_compat_build_stage2_slice6(
			&rom[0], rom.size(), &container[0], container.size());
		const RomCompatSite *before = site_named(base, "patch68k-ext-cache");
		CHECK(before != NULL);
		const char *callee = fact_named(before, "callee-1");
		CHECK(callee != NULL);
		std::vector<uint8_t> broken = rom;
		put_be16(broken, (uint32_t)strtoul(callee, NULL, 16), 0x4e71);
		const RomCompatibilityPlan refused = rom_compat_build_stage2_slice6(
			&broken[0], broken.size(), &container[0], container.size());
		CHECK(!refused.complete());
		CHECK(has_error(refused, "patch68k-ext-cache", ROM_COMPAT_SCHEMA_UNKNOWN));
		CHECK(site_named(refused, "patch68k-ext-cache") == NULL);
	}
}

static void check_slice7_private_apply_control(
	std::vector<uint8_t> rom, const std::vector<uint8_t> &container,
	const char *schema, uint32_t expected_ticks_r24,
	uint32_t expected_reload_start, uint32_t expected_reload_end)
{
	const std::vector<uint8_t> before = rom;
	CHECK(rom_compat_validate_loaded_source(
		&rom[0], rom.size(), &before[0], before.size()).equal());
	std::vector<uint8_t> changed_before_builder = rom;
	changed_before_builder[changed_before_builder.size() - 1] ^= 0x01;
	const RomCompatImageParityResult pre_builder_refusal =
		rom_compat_validate_loaded_source(
			&changed_before_builder[0], changed_before_builder.size(),
			&before[0], before.size());
	CHECK(!pre_builder_refusal.equal());
	CHECK(pre_builder_refusal.mismatch_count() == 1);
	CHECK(pre_builder_refusal.first_mismatch_offset() == rom.size() - 1);
	const RomCompatibilityPlan plan = rom_compat_build_stage2_slice6(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(plan.complete());
	CHECK(plan.trusted_for_private_apply());
	CHECK(plan.decoded_source_snapshot() == rom);
	CHECK(plan.rom_container_snapshot() == container);
	CHECK(rom_compat_profiles_equal(plan.profile_snapshot(), RomCompatProfile()));
	CHECK(strcmp(fact_named(site_named(plan, "patch68k-default-profile"), "schema"),
	             schema) == 0);
	size_t publication_count = 0;
	for (size_t i = 0; i < plan.sites().size(); ++i)
		publication_count += plan.sites()[i].publications.size();
	CHECK(publication_count == 10); /* nine outputs plus the typed VIA source offset */

	const RomCompatPrivateImageResult result =
		apply_private(plan, &rom[0], rom.size(), container);
	CHECK(result.committed());
	CHECK(result.errors().empty());
	CHECK(result.image().size() == 0x500000);
	CHECK(result.applied_write_count() == planned_write_count(plan));
	CHECK(result.applied_write_count() == 1637);
	CHECK(result.runtime_manifest().complete());
	CHECK(result.runtime_manifest().adb_hle_completion_proc() == 0x502fd750);
	CHECK(result.runtime_manifest().adb_native_completion_proc() ==
	      0x50000000 + site_named(plan, "adb-native-completion")->offset);
	CHECK(result.runtime_manifest().guest_ticks_instruction_r24() == expected_ticks_r24);
	CHECK(result.runtime_manifest().exc_riser_armed() == 1);
	const RomCompatSite *riser = site_named(plan, "nk-ee-riser-space");
	CHECK(riser != NULL);
	CHECK(result.runtime_manifest().exc_riser_stub_base() == 0x50000000 + riser->offset);
	CHECK(result.runtime_manifest().exc_riser_stub_end() ==
	      0x50000000 + riser->offset + riser->reservation_size);
	CHECK(result.runtime_manifest().exc_riser_reload_start() == expected_reload_start);
	CHECK(result.runtime_manifest().exc_riser_reload_end() == expected_reload_end);
	CHECK(result.runtime_manifest().sony_driver_offset() == 0);
	CHECK(rom == before);

	std::vector<uint8_t> expected(0x500000, 0);
	memcpy(&expected[0], &rom[0], 0x400000);
	for (size_t i = 0; i < plan.sites().size(); ++i) {
		if (plan.sites()[i].address_space == "decoded-rom") {
			for (size_t j = 0; j < plan.sites()[i].writes.size(); ++j) {
				const RomCompatWrite &write = plan.sites()[i].writes[j];
				memcpy(&expected[write.offset], &write.postimage[0], write.postimage.size());
				CHECK(memcmp(&result.image()[write.offset], &write.postimage[0],
				             write.postimage.size()) == 0);
			}
		}
	}
	memcpy(&expected[0x400000], &expected[0x300000], 0x100000);
	for (size_t i = 0; i < plan.sites().size(); ++i) {
		if (plan.sites()[i].address_space == "high-memory-mirror") {
			for (size_t j = 0; j < plan.sites()[i].writes.size(); ++j) {
				const RomCompatWrite &write = plan.sites()[i].writes[j];
				memcpy(&expected[write.offset], &write.postimage[0], write.postimage.size());
				CHECK(memcmp(&result.image()[write.offset], &write.postimage[0],
				             write.postimage.size()) == 0);
			}
		}
	}
	CHECK(result.image() == expected);

	RomCompatProfile retained_profile;
	retained_profile.retain_scsi_var2 = true;
	const RomCompatibilityPlan retained_plan = rom_compat_build_stage2_slice6(
		&rom[0], rom.size(), &container[0], container.size(), retained_profile);
	CHECK(retained_plan.complete());
	CHECK(strcmp(fact_named(site_named(retained_plan, "patch68k-scsi-vars"),
	                        "scsi-var2"), "retained") == 0);
	const RomCompatPrivateImageResult retained_result =
		apply_private(retained_plan, &rom[0], rom.size(), container, retained_profile);
	CHECK(retained_result.committed());
	static const uint8_t retained_entry[] = {
		0x4e, 0x56, 0xfc, 0x58, 0x48, 0xe7, 0x1f, 0x38
	};
	const char *retained_offset_fact =
		fact_named(site_named(retained_plan, "patch68k-scsi-vars"), "second");
	CHECK(retained_offset_fact != NULL);
	const uint32_t retained_offset =
		(uint32_t)strtoul(retained_offset_fact, NULL, 0);
	CHECK(memcmp(&retained_result.image()[retained_offset], retained_entry,
	             sizeof(retained_entry)) == 0);
	CHECK(result.image() != before);

	/* Slice 10: publication is one fail-closed operation after commit. */
	std::vector<uint8_t> destination(0x500000, 0xa5);
	const std::vector<uint8_t> destination_before = destination;
	RomCompatRuntimeValues published(1, 2, 3, 4, 5, 6, 7, 8, 9);
	const RomCompatRuntimeValues published_before = published;
	CHECK(!result.publish_to(NULL, destination.size(), &published));
	CHECK(!result.publish_to(&destination[0], destination.size() - 1, &published));
	CHECK(!result.publish_to(&destination[0], destination.size() + 1, &published));
	CHECK(!result.publish_to(&destination[0], destination.size(), NULL));
	CHECK(!result.publish_to(
		&destination[0], destination.size(),
		reinterpret_cast<RomCompatRuntimeValues *>(&destination[0])));
	CHECK(!result.publish_to(
		&destination[0], destination.size(),
		reinterpret_cast<RomCompatRuntimeValues *>(
			const_cast<uint8_t *>(&result.image()[0]))));
	CHECK(destination == destination_before);
	CHECK(published.equals(published_before));
	CHECK(result.publish_to(&destination[0], destination.size(), &published));
	CHECK(destination == result.image());
	CHECK(result.runtime_manifest().matches(published));

	/* A committed image is no longer the accepted preimage for the same plan. */
	const RomCompatPrivateImageResult replay = apply_private(
		plan, &result.image()[0], result.image().size(), container);
	CHECK(!replay.committed());
	CHECK(replay.image().empty());
	CHECK(replay.applied_write_count() == 0);
}

static void check_slice7_private_apply_three_family_controls(void)
{
	check_slice7_private_apply_control(
		fixture(0x31e618, (int16_t)-0x944, 0x97e2), trampoline_elf(), "v02.24",
		0x5000bb02, 0x50323638, 0x5032367c);
	check_slice7_private_apply_control(
		fixture(0x31f3b8, (int16_t)-0x964, 0x98a2), trampoline_elf(), "v02.27",
		0x5000bbd2, 0x503244e4, 0x50324528);
	check_slice7_private_apply_control(
		fixture_v0228(), trampoline_elf(0x6c08), "v02.28",
		0x5000bbd2, 0x503244e4, 0x50324528);
}

static RomCompatibilityPlan forged_slice6_plan(const std::vector<RomCompatSite> &sites)
{
	return RomCompatibilityPlan(sites, std::vector<RomCompatError>(),
	                            "stage2-slice6", 88,
	                            rom_compat_slice6_required_sites());
}

static void check_slice7_private_apply_refusals(void)
{
	std::vector<uint8_t> rom = fixture(0x31f3b8, (int16_t)-0x964, 0x98a2);
	std::vector<uint8_t> container = trampoline_elf();
	const RomCompatibilityPlan plan = rom_compat_build_stage2_slice6(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(plan.complete());
	CHECK(plan.trusted_for_private_apply());
	CHECK(plan.decoded_source_snapshot() == rom);

	const RomCompatPrivateImageResult no_source =
		apply_private(plan, NULL, 0, container);
	CHECK(!no_source.committed());
	CHECK(no_source.image().empty());
	CHECK(has_apply_error(no_source, "private-apply", ROM_COMPAT_INPUT_RANGE));
	std::vector<uint8_t> refused_destination(rom.size(), 0xa5);
	const std::vector<uint8_t> refused_destination_before = refused_destination;
	RomCompatRuntimeValues refused_values(1, 2, 3, 4, 5, 6, 7, 8, 9);
	const RomCompatRuntimeValues refused_values_before = refused_values;
	CHECK(!no_source.publish_to(
		&refused_destination[0], refused_destination.size(), &refused_values));
	CHECK(refused_destination == refused_destination_before);
	CHECK(refused_values.equals(refused_values_before));

	const RomCompatPrivateImageResult short_source =
		apply_private(plan, &rom[0], rom.size() - 1, container);
	CHECK(!short_source.committed());
	CHECK(short_source.image().empty());
	CHECK(has_apply_error(short_source, "private-apply", ROM_COMPAT_INPUT_RANGE));
	std::vector<uint8_t> oversized = rom;
	oversized.push_back(0);
	const RomCompatPrivateImageResult oversized_source =
		apply_private(plan, &oversized[0], oversized.size(), container);
	CHECK(!oversized_source.committed());
	CHECK(oversized_source.image().empty());
	CHECK(has_apply_error(oversized_source, "private-apply", ROM_COMPAT_INPUT_RANGE));

	CHECK(!plan_covers_decoded_offset(plan, 0x3fffff));
	std::vector<uint8_t> uncovered_change = rom;
	uncovered_change[0x3fffff] ^= 1;
	const RomCompatPrivateImageResult uncovered_result =
		apply_private(plan, &uncovered_change[0], uncovered_change.size(), container);
	CHECK(!uncovered_result.committed());
	CHECK(uncovered_result.image().empty());
	CHECK(has_apply_error(uncovered_result, "private-apply", ROM_COMPAT_PREIMAGE));

	/* Target refusal 1: malformed high-memory mirror site offset below 0x400000 does not underflow */
	std::vector<RomCompatSite> malformed_sites = plan.sites();
	RomCompatSite malformed_site;
	malformed_site.name = "malformed-high-memory-site";
	malformed_site.address_space = "high-memory-mirror";
	malformed_site.offset = 0x00050000; // invalid offset below 0x400000
	malformed_site.expected_preimage = std::vector<uint8_t>(4, 0);
	malformed_sites.push_back(malformed_site);
	const RomCompatibilityPlan malformed_plan = forged_slice6_plan(malformed_sites);
	const RomCompatPrivateImageResult malformed_result =
		rom_compat_apply_private_image(malformed_plan, &rom[0], rom.size(), &container[0], container.size(), plan.profile_snapshot());
	CHECK(!malformed_result.committed());
	CHECK(malformed_result.image().empty());
	CHECK(has_apply_error(malformed_result, "malformed-high-memory-site", ROM_COMPAT_INPUT_RANGE));

	/* Target refusal 2: expected high-memory mirror hash mismatch causes ROM_COMPAT_CHECKSUM refusal */
	const RomCompatibilityPlan forged_hash_plan =
		rom_compat_test_forge_plan_with_expected_mirror_hash(plan, 0x1234567890123456ULL);
	const RomCompatPrivateImageResult mirror_mismatch_result =
		rom_compat_apply_private_image(forged_hash_plan, &rom[0], rom.size(), &container[0], container.size(), plan.profile_snapshot());
	CHECK(!mirror_mismatch_result.committed());
	CHECK(mirror_mismatch_result.image().empty());
	CHECK(has_apply_error(mirror_mismatch_result, "high-memory-mirror", ROM_COMPAT_CHECKSUM));

	/* Target refusal 3: plan missing expected mirror hash (zero hash) causes ROM_COMPAT_CHECKSUM refusal */
	const RomCompatibilityPlan zero_hash_plan =
		rom_compat_test_forge_plan_with_expected_mirror_hash(plan, 0);
	const RomCompatPrivateImageResult zero_hash_result =
		rom_compat_apply_private_image(zero_hash_plan, &rom[0], rom.size(), &container[0], container.size(), plan.profile_snapshot());
	CHECK(!zero_hash_result.committed());
	CHECK(zero_hash_result.image().empty());
	CHECK(has_apply_error(zero_hash_result, "high-memory-mirror", ROM_COMPAT_CHECKSUM));

	std::vector<uint8_t> changed_container = container;
	changed_container.back() ^= 1;
	const RomCompatPrivateImageResult container_result =
		apply_private(plan, &rom[0], rom.size(), changed_container);
	CHECK(!container_result.committed());
	CHECK(container_result.image().empty());
	CHECK(has_apply_error(container_result, "private-apply-context",
	                      ROM_COMPAT_PREIMAGE));
	std::vector<uint8_t> short_container(container.begin(), container.end() - 1);
	const RomCompatPrivateImageResult short_container_result =
		apply_private(plan, &rom[0], rom.size(), short_container);
	CHECK(!short_container_result.committed());
	CHECK(short_container_result.image().empty());
	CHECK(has_apply_error(short_container_result, "private-apply-context",
	                      ROM_COMPAT_INPUT_RANGE));
	RomCompatProfile changed_profile;
	changed_profile.native_display = false;
	const RomCompatPrivateImageResult profile_result =
		apply_private(plan, &rom[0], rom.size(), container, changed_profile);
	CHECK(!profile_result.committed());
	CHECK(profile_result.image().empty());
	CHECK(has_apply_error(profile_result, "private-apply-context",
	                      ROM_COMPAT_SCHEMA_UNKNOWN));

    // Transport-origin mode cannot change between sealed plan and apply.
    RomCompatProfile changed_transport=plan.profile_snapshot();
    changed_transport.cuda_active_receive=!changed_transport.cuda_active_receive;
    const auto transport_result=apply_private(plan,rom.data(),rom.size(),container,changed_transport);
    CHECK(!transport_result.committed() && transport_result.image().empty());
    CHECK(has_apply_error(transport_result,"private-apply-context",ROM_COMPAT_SCHEMA_UNKNOWN));

	/* The admission bit is part of the sealed profile, not a late switch.
	 * A plan made for exact 128 MiB must reject an apply under the otherwise
	 * identical gate-off profile. */
	RomCompatProfile ram128;
	ram128.ram_size = 0x08000000;
	ram128.experimental_128m_pmdt = true;
	const RomCompatibilityPlan ram128_plan = rom_compat_build_stage2_slice6(
		&rom[0], rom.size(), &container[0], container.size(), ram128);
	CHECK(ram128_plan.complete());
	RomCompatProfile ram128_gate_off = ram128;
	ram128_gate_off.experimental_128m_pmdt = false;
	const RomCompatPrivateImageResult ram128_gate_mismatch =
		rom_compat_apply_private_image(ram128_plan, &rom[0], rom.size(),
		                               &container[0], container.size(), ram128_gate_off);
	CHECK(!ram128_gate_mismatch.committed());
	CHECK(has_apply_error(ram128_gate_mismatch, "private-apply-context",
	                      ROM_COMPAT_SCHEMA_UNKNOWN));

	std::vector<RomCompatError> seeded_errors;
	rom_compat_error(seeded_errors, "fixture", ROM_COMPAT_PREIMAGE, "incomplete");
	const RomCompatibilityPlan incomplete(
		plan.sites(), seeded_errors, "stage2-slice6", 88,
		rom_compat_slice6_required_sites());
	const RomCompatPrivateImageResult incomplete_result =
		apply_private(incomplete, &rom[0], rom.size(), container);
	CHECK(!incomplete_result.committed());
	CHECK(incomplete_result.image().empty());
	CHECK(has_apply_error(incomplete_result, "private-apply", ROM_COMPAT_SCHEMA_UNKNOWN));

	std::vector<RomCompatSite> arbitrary_sites(88);
	for (size_t i = 0; i < arbitrary_sites.size(); ++i) {
		std::ostringstream name;
		name << "forged-site-" << i;
		arbitrary_sites[i].name = name.str();
	}
	const RomCompatibilityPlan zero_write_forgery(
		arbitrary_sites, std::vector<RomCompatError>(), "stage2-slice6", 88);
	CHECK(zero_write_forgery.complete());
	CHECK(!zero_write_forgery.trusted_for_private_apply());
	const RomCompatPrivateImageResult zero_write_result =
		apply_private(zero_write_forgery, &rom[0], rom.size(), container);
	CHECK(!zero_write_result.committed());
	CHECK(zero_write_result.image().empty());
	CHECK(zero_write_result.applied_write_count() == 0);
	CHECK(has_apply_error(zero_write_result, "private-apply", ROM_COMPAT_SCHEMA_UNKNOWN));
	std::vector<RomCompatError> forged_manifest_errors;
	const RomCompatRuntimeManifest forged_manifest = rom_compat_collect_runtime_manifest(
		zero_write_forgery, RomCompatProfile(), forged_manifest_errors);
	CHECK(!forged_manifest.complete());
	CHECK(!forged_manifest_errors.empty());
	CHECK(forged_manifest_errors[0].site == "runtime-manifest");
	CHECK(forged_manifest_errors[0].code == ROM_COMPAT_SCHEMA_UNKNOWN);

	/* Attack every publication-set refusal independently of the private seal. */
	size_t callback_index = 0;
	while (callback_index < plan.sites().size() &&
	       plan.sites()[callback_index].name != "adb-hle-callback-space")
		++callback_index;
	CHECK(callback_index < plan.sites().size());
	CHECK(plan.sites()[callback_index].publications.size() == 1);
	size_t native_completion_index = 0;
	while (native_completion_index < plan.sites().size() &&
	       plan.sites()[native_completion_index].name != "adb-native-completion")
		++native_completion_index;
	CHECK(native_completion_index < plan.sites().size());
	CHECK(plan.sites()[native_completion_index].publications.size() == 1);

	std::vector<RomCompatSite> publication_sites = plan.sites();
	publication_sites[callback_index].publications.clear();
	std::vector<RomCompatError> publication_errors;
	RomCompatRuntimePublicationValidation publication_validation =
		rom_compat_validate_runtime_publications(
			publication_sites, RomCompatProfile(), publication_errors);
	CHECK(!publication_validation.valid());
	CHECK(has_manifest_error(publication_errors, ROM_COMPAT_MISSING));

	publication_sites = plan.sites();
	publication_sites[native_completion_index].publications.clear();
	publication_errors.clear();
	publication_validation = rom_compat_validate_runtime_publications(
		publication_sites, RomCompatProfile(), publication_errors);
	CHECK(!publication_validation.valid());
	CHECK(has_manifest_error(publication_errors, ROM_COMPAT_MISSING));

	publication_sites = plan.sites();
	publication_sites[callback_index].publications.push_back(
		publication_sites[callback_index].publications[0]);
	publication_errors.clear();
	publication_validation = rom_compat_validate_runtime_publications(
		publication_sites, RomCompatProfile(), publication_errors);
	CHECK(!publication_validation.valid());
	CHECK(has_manifest_error(publication_errors, ROM_COMPAT_AMBIGUOUS));

	publication_sites = plan.sites();
	publication_sites[0].publications.push_back(
		RomCompatPublication{"unexpected-runtime-output", 0x12345678});
	publication_errors.clear();
	publication_validation = rom_compat_validate_runtime_publications(
		publication_sites, RomCompatProfile(), publication_errors);
	CHECK(!publication_validation.valid());
	CHECK(has_manifest_error(publication_errors, ROM_COMPAT_SCHEMA_UNKNOWN));

	publication_sites = plan.sites();
	publication_sites[native_completion_index].publications[0].value ^= 1;
	publication_errors.clear();
	publication_validation = rom_compat_validate_runtime_publications(
		publication_sites, RomCompatProfile(), publication_errors);
	CHECK(!publication_validation.valid());
	CHECK(has_manifest_error(publication_errors, ROM_COMPAT_SCHEMA_UNKNOWN));

	publication_sites = plan.sites();
	publication_sites[callback_index].publications[0].value ^= 1;
	publication_errors.clear();
	publication_validation = rom_compat_validate_runtime_publications(
		publication_sites, RomCompatProfile(), publication_errors);
	CHECK(!publication_validation.valid());
	CHECK(has_manifest_error(publication_errors, ROM_COMPAT_SCHEMA_UNKNOWN));

	publication_sites = plan.sites();
	const RomCompatPublication moved_publication =
		publication_sites[callback_index].publications[0];
	publication_sites[callback_index].publications.clear();
	CHECK(callback_index != 0);
	publication_sites[0].publications.push_back(moved_publication);
	publication_errors.clear();
	publication_validation = rom_compat_validate_runtime_publications(
		publication_sites, RomCompatProfile(), publication_errors);
	CHECK(!publication_validation.valid());
	CHECK(has_manifest_error(publication_errors, ROM_COMPAT_SCHEMA_UNKNOWN));

	publication_sites = plan.sites();
	publication_errors.clear();
	publication_validation = rom_compat_validate_runtime_publications(
		publication_sites, RomCompatProfile(), publication_errors);
	CHECK(publication_validation.valid());
	CHECK(publication_errors.empty());

	/* A late post-plan mutation cannot expose a partially committed prefix. */
	std::vector<uint8_t> changed = rom;
	const RomCompatSite &late_site = plan.sites().back();
	CHECK(!late_site.expected_preimage.empty());
	changed[late_site.offset + late_site.expected_preimage.size() - 1] ^= 1;
	const std::vector<uint8_t> changed_before = changed;
	const RomCompatPrivateImageResult late_mismatch =
		apply_private(plan, &changed[0], changed.size(), container);
	CHECK(!late_mismatch.committed());
	CHECK(late_mismatch.image().empty());
	CHECK(late_mismatch.applied_write_count() == 0);
	CHECK(changed == changed_before);
	CHECK(has_apply_error(late_mismatch, late_site.name.c_str(), ROM_COMPAT_PREIMAGE));

	/* Read-only validation sites are rechecked too, not only attached writes. */
	const RomCompatSite *observed = site_named(plan, "adb-native-completion");
	CHECK(observed && observed->writes.empty() && !observed->expected_preimage.empty());
	changed = rom;
	changed[observed->offset] ^= 1;
	const RomCompatPrivateImageResult observed_mismatch =
		apply_private(plan, &changed[0], changed.size(), container);
	CHECK(!observed_mismatch.committed());
	CHECK(observed_mismatch.image().empty());
	CHECK(has_apply_error(observed_mismatch, observed->name.c_str(), ROM_COMPAT_PREIMAGE));

	std::vector<RomCompatSite> forged = plan.sites();
	CHECK(!forged[0].writes.empty());
	forged[0].writes[0].postimage.pop_back();
	RomCompatibilityPlan bad_lengths = forged_slice6_plan(forged);
	CHECK(bad_lengths.complete()); /* Executor must distrust public plan construction. */
	const RomCompatPrivateImageResult bad_lengths_result =
		apply_private(bad_lengths, &rom[0], rom.size(), container);
	CHECK(!bad_lengths_result.committed());
	CHECK(bad_lengths_result.image().empty());
	CHECK(has_apply_error(bad_lengths_result, "cafpm-call-1/write-1",
	                      ROM_COMPAT_SCHEMA_UNKNOWN));

	forged = plan.sites();
	CHECK(!forged[0].writes[0].postimage.empty());
	forged[0].writes[0].postimage[0] ^= 1;
	const RomCompatPrivateImageResult postimage_forgery = apply_private(
		forged_slice6_plan(forged), &rom[0], rom.size(), container);
	CHECK(!postimage_forgery.committed());
	CHECK(postimage_forgery.image().empty());
	CHECK(has_apply_error(postimage_forgery, "private-apply", ROM_COMPAT_SCHEMA_UNKNOWN));

	forged = plan.sites();
	for (size_t i = 0; i < forged.size(); ++i)
		forged[i].writes.clear();
	const RomCompatPrivateImageResult cleared_writes = apply_private(
		forged_slice6_plan(forged), &rom[0], rom.size(), container);
	CHECK(!cleared_writes.committed());
	CHECK(cleared_writes.image().empty());
	CHECK(cleared_writes.applied_write_count() == 0);
	CHECK(has_apply_error(cleared_writes, "private-apply", ROM_COMPAT_SCHEMA_UNKNOWN));

	forged = plan.sites();
	forged[0].writes.push_back(forged[0].writes[0]);
	const RomCompatPrivateImageResult overlap_result = apply_private(
		forged_slice6_plan(forged), &rom[0], rom.size(), container);
	CHECK(!overlap_result.committed());
	CHECK(overlap_result.image().empty());
	CHECK(has_apply_error(overlap_result, "private-apply", ROM_COMPAT_OVERLAP));

	forged = plan.sites();
	forged[0].writes[0].offset = 0xfffffffc;
	const RomCompatPrivateImageResult range_result = apply_private(
		forged_slice6_plan(forged), &rom[0], rom.size(), container);
	CHECK(!range_result.committed());
	CHECK(range_result.image().empty());
	CHECK(has_apply_error(range_result, "cafpm-call-1/write-1",
	                      ROM_COMPAT_INPUT_RANGE));

	forged = plan.sites();
	size_t owner_index = 0;
	while (owner_index < forged.size() &&
	       forged[owner_index].name != "adb-hle-callback-space")
		++owner_index;
	CHECK(owner_index < forged.size());
	RomCompatSite &owner = forged[owner_index];
	CHECK(owner.reservation_size != 0 && owner.writes.size() == 1);
	RomCompatWrite &escaped = owner.writes[0];
	escaped.offset = owner.offset + owner.reservation_size - 1;
	escaped.preimage.assign(&rom[escaped.offset],
	                        &rom[escaped.offset + escaped.postimage.size()]);
	const RomCompatPrivateImageResult owner_result = apply_private(
		forged_slice6_plan(forged), &rom[0], rom.size(), container);
	CHECK(!owner_result.committed());
	CHECK(owner_result.image().empty());
	CHECK(has_apply_error(owner_result, "adb-hle-callback-space/write-1",
	                      ROM_COMPAT_INPUT_RANGE));

	forged = plan.sites();
	RomCompatWrite foreign_write = forged[0].writes[0];
	forged[13].writes.push_back(foreign_write); /* trampoline-elf: rom-container */
	CHECK(forged[13].address_space == "rom-container");
	const RomCompatPrivateImageResult foreign_result = apply_private(
		forged_slice6_plan(forged), &rom[0], rom.size(), container);
	CHECK(!foreign_result.committed());
	CHECK(foreign_result.image().empty());
	CHECK(has_apply_error(foreign_result, "trampoline-elf", ROM_COMPAT_SCHEMA_UNKNOWN));

	const RomCompatibilityPlan wrong_coverage(
		plan.sites(), std::vector<RomCompatError>(), "stage2-slice5", 88,
		rom_compat_slice6_required_sites());
	CHECK(wrong_coverage.complete());
	const RomCompatPrivateImageResult wrong_coverage_result =
		apply_private(wrong_coverage, &rom[0], rom.size(), container);
	CHECK(!wrong_coverage_result.committed());
	CHECK(wrong_coverage_result.image().empty());
	CHECK(has_apply_error(wrong_coverage_result, "private-apply",
	                      ROM_COMPAT_SCHEMA_UNKNOWN));
}

static void check_slice9_image_and_runtime_comparators(void)
{
	const uint8_t production[] = {0x10, 0x20, 0x30, 0x40};
	const uint8_t equal[] = {0x10, 0x20, 0x30, 0x40};
	RomCompatImageParityResult result = rom_compat_compare_images(
		production, sizeof(production), equal, sizeof(equal));
	CHECK(result.equal());
	CHECK(!result.has_mismatch());
	CHECK(result.mismatch_count() == 0);
	CHECK(result.production_size() == 4);
	CHECK(result.expected_size() == 4);

	const uint8_t changed[] = {0x10, 0x21, 0x30, 0x41};
	result = rom_compat_compare_images(
		production, sizeof(production), changed, sizeof(changed));
	CHECK(!result.equal());
	CHECK(result.has_mismatch());
	CHECK(result.mismatch_count() == 2);
	CHECK(result.first_mismatch_offset() == 1);
	CHECK(result.production_byte() == 0x20);
	CHECK(result.expected_byte() == 0x21);

	result = rom_compat_compare_images(production, 3, equal, 4);
	CHECK(!result.equal());
	CHECK(result.mismatch_count() == 1);
	CHECK(result.first_mismatch_offset() == 3);
	CHECK(result.production_byte() == 0);
	CHECK(result.expected_byte() == 0x40);

	result = rom_compat_compare_images(production, 4, equal, 2);
	CHECK(!result.equal());
	CHECK(result.mismatch_count() == 2);
	CHECK(result.first_mismatch_offset() == 2);
	CHECK(result.production_byte() == 0x30);
	CHECK(result.expected_byte() == 0);

	result = rom_compat_compare_images(NULL, 4, equal, 4);
	CHECK(!result.equal());
	CHECK(result.mismatch_count() == 4);
	CHECK(result.first_mismatch_offset() == 0);

	result = rom_compat_compare_images(NULL, 0, NULL, 0);
	CHECK(result.equal());

	const RomCompatRuntimeValues runtime_a(
		0x502fd750, 0x500098a2, 0x5000bbd2, 1, 0x50318000, 0x5031801c,
		0x503244e4, 0x50324528, 0);
	const RomCompatRuntimeValues runtime_equal(
		0x502fd750, 0x500098a2, 0x5000bbd2, 1, 0x50318000, 0x5031801c,
		0x503244e4, 0x50324528, 0);
	const RomCompatRuntimeValues runtime_changed(
		0x502fd750, 0x500097e2, 0x5000bbd2, 1, 0x50318000, 0x5031801c,
		0x503244e4, 0x50324528, 0);
	CHECK(runtime_a.equals(runtime_equal));
	CHECK(!runtime_a.equals(runtime_changed));
	CHECK(!RomCompatRuntimeManifest().matches(runtime_a));
}

static void check_slice13_classifier_and_refusals(void)
{
	/* Verify 88 required sites list */
	const std::vector<std::string> req_sites = rom_compat_slice6_required_sites();
	CHECK(req_sites.size() == 88U);

	/* Verify category (d) non-derivable classification on schema error */
	std::vector<uint8_t> rom = fixture(0x31f3b8, (int16_t)-0x964, 0x98a2);
	std::vector<uint8_t> container = trampoline_elf();
	const RomCompatibilityPlan plan = rom_compat_build_stage2_slice6(
		&rom[0], rom.size(), &container[0], container.size());
	CHECK(plan.complete());
	CHECK(plan.sites().size() == 88U);

	/* Forge a plan with a schema error (Category d) */
	std::vector<RomCompatError> schema_errors;
	rom_compat_error(schema_errors, "forged-schema-site", ROM_COMPAT_SCHEMA_UNKNOWN, "unknown schema");
	const RomCompatibilityPlan schema_err_plan(
		plan.sites(), schema_errors, "stage2-slice6", 88,
		rom_compat_slice6_required_sites());
	CHECK(!schema_err_plan.complete());
	CHECK(schema_err_plan.errors().size() == 1U);
	CHECK(schema_err_plan.errors()[0].code == ROM_COMPAT_SCHEMA_UNKNOWN);

	/* Forge a plan with a drift error (Category c) */
	std::vector<RomCompatError> drift_errors;
	rom_compat_error(drift_errors, "forged-drift-site", ROM_COMPAT_PREIMAGE, "preimage changed");
	const RomCompatibilityPlan drift_err_plan(
		plan.sites(), drift_errors, "stage2-slice6", 88,
		rom_compat_slice6_required_sites());
	CHECK(!drift_err_plan.complete());
	CHECK(drift_err_plan.errors().size() == 1U);
	CHECK(drift_err_plan.errors()[0].code == ROM_COMPAT_PREIMAGE);
}

int main(void)
{
	check_legacy_paravirtual_riser_space();
	check_pinned_control();
	check_v0224_moved_shapes();
	check_v0213_slice1_shapes_and_refusals();
	check_unadmitted_904_shapes_refuse();
	check_errors_aggregate();
	check_unknown_schema_and_branch_reach();
	check_elf_schema_and_refusals();
	check_allocation_and_overlap_refusals();
	check_slice3_pinned_control();
	check_slice3_v0224_control();
	check_slice3_v0213_variants();
	check_slice3_refusals();
	check_slice4_pinned_control();
	check_slice4_v0224_control();
	check_slice4_v0213_variants();
	check_slice4_profile_controls();
	check_slice4_refusals();
	check_slice5_pinned_control();
	check_slice5_v0224_and_native_controls();
	check_slice5_v0213_variants();
	check_slice5_refusals();
	check_slice6_pinned_control();
	check_slice6_v0224_control();
	check_slice6_v0228_control();
	check_slice6_v0227_881_and_v0228_adb_refusal();
	check_slice6_refusals();
	check_selection_policy_controls();
	check_slice7_private_apply_three_family_controls();
	check_slice7_private_apply_refusals();
	check_slice9_image_and_runtime_comparators();
	check_slice13_classifier_and_refusals();
	printf("test_rom_compat_plan: %d checks passed\n", checks);
	return 0;
}
