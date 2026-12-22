/*
 *  test_trampoline_loader.cpp - NS_M18 Stage 2b, T1 G-gate (placement unit).
 *
 *  Standalone (no kpx_cpu / no emulator link; mirrors test_openfirmware_ci).
 *  Loads the real staged MacOS.elf, exercises the pure parse + place core
 *  against a flat mock guest-RAM buffer, and asserts:
 *    - the 2 PT_LOAD land at vaddr 0x100000 (data) / 0x200000 (exec);
 *    - segment filesz/memsz match the pinned manifest, entry = 0x20f078;
 *    - placed file bytes are byte-identical to the asset;
 *    - the data BSS tail (0x19920 - 0x6bc0) is zero-filled;
 *    - the asset FNV-1a-64 matches the pinned manifest (A-4 integrity);
 *    - placement REFUSES when the aperture cannot hold the image (Stop-rule #6).
 *
 *  This is the placement half of G2b.a; the PIC-stub-runs half is owed to T3
 *  launch + the post-S1 boot.
 */

#ifndef TRAMPOLINE_LOADER_STANDALONE_TEST
#define TRAMPOLINE_LOADER_STANDALONE_TEST
#endif
#include "trampoline_loader.h"
#include "rom_decode.hpp"
#include "rom_identity_digest.hpp"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int n_pass = 0;
#define CHECK(cond) do { if (!(cond)) { \
	fprintf(stderr, "FAIL: %s (line %d)\n", #cond, __LINE__); abort(); } n_pass++; } while (0)

/* Mock guest aperture: guest addr 0 maps to g_ram[0]. */
static uint8_t *g_ram = NULL;
static uint8_t *mock_xlate(uint32_t addr, void * /*ctx*/) { return g_ram + addr; }

static uint8_t *load_file(const char *path, size_t *out_len)
{
	FILE *f = fopen(path, "rb");
	if (!f) return NULL;
	fseek(f, 0, SEEK_END);
	long sz = ftell(f);
	rewind(f);
	uint8_t *b = (uint8_t *)malloc((size_t)sz);
	size_t rd = fread(b, 1, (size_t)sz, f);
	fclose(f);
	if (rd != (size_t)sz) { free(b); return NULL; }
	*out_len = (size_t)sz;
	return b;
}

static void test_compressed_prcl_range_parser(void)
{
	uint8_t fixture[0x180];
	uint32_t off = 0, size = 0;
	int schema = -1;
	char err[160] = {0};

	memset(fixture, 0, sizeof fixture);
	snprintf((char *)fixture, 0x100,
	         "<CHRP-BOOT>\rh# 000100 constant lzss-offset\r"
	         "h# 000014 constant lzss-size\r"
	         "h# 000114 constant info-size\r");
	memcpy(fixture + 0x100, "prcl", 4);
	CHECK(rom_parse_compressed_prcl_range(fixture, sizeof fixture, &off, &size,
	                                      &schema, err, sizeof err));
	CHECK(off == 0x100 && size == 0x14 && schema == ROM_PRCL_SCHEMA_LZSS);

	memset(fixture, 0, sizeof fixture);
	snprintf((char *)fixture, 0x100,
	         "<CHRP-BOOT>\rh# 000100 constant parcels-offset\r"
	         "h# 000014 constant parcels-size\r"
	         "h# 000114 constant info-size\r");
	memcpy(fixture + 0x100, "prcl", 4);
	CHECK(rom_parse_compressed_prcl_range(fixture, sizeof fixture, &off, &size,
	                                      &schema, err, sizeof err));
	CHECK(schema == ROM_PRCL_SCHEMA_PARCELS);

	/* Duplicate, mixed, partial, inconsistent, bad-magic, and out-of-range
	 * declarations all refuse instead of selecting the first plausible pair. */
	strncat((char *)fixture, "h# 000100 constant parcels-offset\r", 0xff - strlen((char *)fixture));
	CHECK(!rom_parse_compressed_prcl_range(fixture, sizeof fixture, &off, &size,
	                                       &schema, err, sizeof err));

	memset(fixture, 0, sizeof fixture);
	snprintf((char *)fixture, 0x100,
	         "<CHRP-BOOT>\rh# 000100 constant parcels-offset\r"
	         "h# 000014 constant parcels-size\r"
	         "h# 000100 constant lzss-offset\r"
	         "h# 000014 constant lzss-size\r"
	         "h# 000114 constant info-size\r");
	memcpy(fixture + 0x100, "prcl", 4);
	CHECK(!rom_parse_compressed_prcl_range(fixture, sizeof fixture, &off, &size,
	                                       &schema, err, sizeof err));

	memset(fixture, 0, sizeof fixture);
	snprintf((char *)fixture, 0x100,
	         "<CHRP-BOOT>\rh# 000100 constant lzss-offset\r"
	         "h# 000014 constant info-size\r");
	CHECK(!rom_parse_compressed_prcl_range(fixture, sizeof fixture, &off, &size,
	                                       &schema, err, sizeof err));

	memset(fixture, 0, sizeof fixture);
	snprintf((char *)fixture, 0x100,
	         "<CHRP-BOOT>\rh# 000100 constant lzss-offset\r"
	         "h# 000014 constant lzss-size\r"
	         "h# 000115 constant info-size\r");
	memcpy(fixture + 0x100, "prcl", 4);
	CHECK(!rom_parse_compressed_prcl_range(fixture, sizeof fixture, &off, &size,
	                                       &schema, err, sizeof err));
	memcpy(fixture + 0x100, "nope", 4);
	fixture[strstr((char *)fixture, "000115 constant info-size") - (char *)fixture + 5] = '4';
	CHECK(!rom_parse_compressed_prcl_range(fixture, sizeof fixture, &off, &size,
	                                       &schema, err, sizeof err));

	memset(fixture, 0, sizeof fixture);
	snprintf((char *)fixture, sizeof fixture,
	         "<CHRP-BOOT>\rh# 000170 constant lzss-offset\r"
	         "h# 000020 constant lzss-size\r"
	         "h# 000190 constant info-size\r");
	CHECK(!rom_parse_compressed_prcl_range(fixture, sizeof fixture, &off, &size,
	                                       &schema, err, sizeof err));
}

/* #1078: tramp_identity_bat_for_range() — the self-authored real-mode-identity
 * BAT sizing used by the S2b launch seam (docs/newworld-boot/
 * I1078-CHRP-LAUNCH-TRANSLATION-ORACLE-CAPTURE.md). Pure logic, no asset. */
static void test_identity_bat_for_range(void)
{
	uint32_t batu = 0, batl = 0;

	/* The real, live-loaded Trampoline ranges (default family): exec segment
	 * [0x200000, 0x210260) and data segment [0x100000, 0x119920) each fit in
	 * one 128 KiB block, block-aligned already. */
	CHECK(tramp_identity_bat_for_range(0x200000u, 0x10260u, &batu, &batl));
	CHECK(batu == (0x200000u | 0x3u));   /* BEPI=0x200000, BL=0 (128 KiB), Vs=Vp=1 */
	CHECK(batl == (0x200000u | 0x2u));   /* BRPN==BEPI, WIMG=0, PP=2 */

	CHECK(tramp_identity_bat_for_range(0x100000u, 0x19920u, &batu, &batl));
	CHECK(batu == (0x100000u | 0x3u));
	CHECK(batl == (0x100000u | 0x2u));

	/* A range that needs the next block size up (just over 128 KiB). */
	CHECK(tramp_identity_bat_for_range(0x400000u, 0x20001u, &batu, &batl));
	CHECK(batu == (0x400000u | (1u << 2) | 0x3u));   /* BL=1 -> 256 KiB */
	CHECK(batl == (0x400000u | 0x2u));

	/* A base that is NOT itself aligned to the block size its own extent needs
	 * must still round the BLOCK down to a valid aligned base that covers the
	 * whole range (never coerces the base up past the start of the range). */
	CHECK(tramp_identity_bat_for_range(0x210000u, 0x1000u, &batu, &batl));
	CHECK(batu == (0x200000u | 0x3u));   /* aligned down to the 128 KiB block */
	CHECK(batl == (0x200000u | 0x2u));
	CHECK((batu & 0xfffe0000u) <= 0x210000u);
	CHECK(((batu & 0xfffe0000u) + 0x20000u) >= 0x211000u);

	/* size == 0 refuses (never a phantom always-true zero-size BAT). */
	CHECK(!tramp_identity_bat_for_range(0x200000u, 0, &batu, &batl));

	/* A range that wraps past the 4 GiB top refuses. */
	CHECK(!tramp_identity_bat_for_range(0xfffff000u, 0x2000u, &batu, &batl));

	/* A range wider than the architectural max block (256 MiB) refuses rather
	 * than silently picking an oversized/invalid block. */
	CHECK(!tramp_identity_bat_for_range(0x00000000u, 0x20000000u, &batu, &batl));

	/* NULL output pointers refuse rather than crash. */
	CHECK(!tramp_identity_bat_for_range(0x200000u, 0x1000u, NULL, &batl));
	CHECK(!tramp_identity_bat_for_range(0x200000u, 0x1000u, &batu, NULL));
}

/* #1078 architecture-review fix (findings #1/#2/#6): tramp_identity_bat_plan_
 * for_ranges() — the all-or-nothing preflight the S2b launch seam now goes
 * through before publishing ANY BAT. Covers: an alignment-driven enlargement
 * that still fits without collision, the overlapping-ROUNDED-blocks case the
 * review flagged as the main correctness gap, oversubscription (more ranges
 * than BAT pairs), a per-range sizing failure, and confirms every refusal
 * path leaves out_plan completely untouched (no partial apply). */
static void test_identity_bat_plan_for_ranges(void)
{
	char err[256];

	/* The real, live-loaded Trampoline ranges (default family): two disjoint
	 * ranges whose rounded blocks also don't collide - the ordinary success
	 * case, including one range (data, 0x100000/0x19920) that needs rounding
	 * up past its raw extent (an alignment-driven enlargement) while still
	 * fitting cleanly next to the other block. */
	{
		TrampExecutableRange ranges[2] = {
			{0x200000u, 0x10260u},
			{0x100000u, 0x19920u},
		};
		TrampIdentityBatPlan plan;
		memset(&plan, 0, sizeof plan);
		CHECK(tramp_identity_bat_plan_for_ranges(ranges, 2, 2, &plan, err, sizeof err));
		CHECK(plan.n_blocks == 2);
		CHECK(plan.batu[0] == (0x200000u | 0x3u));
		CHECK(plan.batl[0] == (0x200000u | 0x2u));
		CHECK(plan.batu[1] == (0x100000u | 0x3u));
		CHECK(plan.batl[1] == (0x100000u | 0x2u));
	}

	/* Overlapping-rounded-blocks case (the main correctness gap the review
	 * flagged): two ranges whose RAW extents are disjoint - [0x300000,
	 * 0x301000) and [0x310000,0x311000) don't overlap - but whose 128 KiB-
	 * block-aligned roundings both land on the SAME [0x300000,0x320000)
	 * block (0x310000 & ~0x1ffff == 0x300000). Must be detected and refused,
	 * not published. out_plan must be left untouched (still the sentinel
	 * pattern this test pre-fills it with), proving no partial apply. */
	{
		TrampExecutableRange ranges[2] = {
			{0x300000u, 0x1000u},
			{0x310000u, 0x1000u},
		};
		TrampIdentityBatPlan plan;
		memset(&plan, 0xAA, sizeof plan);   /* sentinel: any zero byte proves a write */
		err[0] = 0;
		CHECK(!tramp_identity_bat_plan_for_ranges(ranges, 2, 2, &plan, err, sizeof err));
		CHECK(err[0] != 0);   /* loud - a message was produced, not a silent false */
		CHECK(strstr(err, "OVERLAP") != NULL);
		unsigned char *raw = (unsigned char *)&plan;
		bool untouched = true;
		for (size_t i = 0; i < sizeof plan; ++i)
			if (raw[i] != 0xAA) { untouched = false; break; }
		CHECK(untouched);
	}

	/* Publisher-failure-path: more placed ranges than available BAT pairs
	 * refuses explicitly (no silent first-N truncation), and again leaves
	 * out_plan untouched. */
	{
		TrampExecutableRange ranges[3] = {
			{0x200000u, 0x1000u},
			{0x210000u, 0x1000u},
			{0x220000u, 0x1000u},
		};
		TrampIdentityBatPlan plan;
		memset(&plan, 0xAA, sizeof plan);
		err[0] = 0;
		CHECK(!tramp_identity_bat_plan_for_ranges(ranges, 3, 2, &plan, err, sizeof err));
		CHECK(err[0] != 0);
		unsigned char *raw = (unsigned char *)&plan;
		bool untouched = true;
		for (size_t i = 0; i < sizeof plan; ++i)
			if (raw[i] != 0xAA) { untouched = false; break; }
		CHECK(untouched);
	}

	/* A per-range sizing failure (one range too wide for any BAT block) among
	 * otherwise-valid ranges refuses the WHOLE plan, not just that range. */
	{
		TrampExecutableRange ranges[2] = {
			{0x200000u, 0x1000u},
			{0x00000000u, 0x20000000u},   /* > 256 MiB, unsizeable */
		};
		TrampIdentityBatPlan plan;
		memset(&plan, 0xAA, sizeof plan);
		err[0] = 0;
		CHECK(!tramp_identity_bat_plan_for_ranges(ranges, 2, 2, &plan, err, sizeof err));
		CHECK(err[0] != 0);
		unsigned char *raw = (unsigned char *)&plan;
		bool untouched = true;
		for (size_t i = 0; i < sizeof plan; ++i)
			if (raw[i] != 0xAA) { untouched = false; break; }
		CHECK(untouched);
	}

	/* NULL/degenerate arguments refuse rather than crash, and (like every other
	 * refusal path above) must not partially populate a plan the caller passed
	 * a real pointer for. */
	{
		TrampIdentityBatPlan plan;
		memset(&plan, 0xAA, sizeof plan);
		CHECK(!tramp_identity_bat_plan_for_ranges(NULL, 1, 2, &plan, err, sizeof err));
		{
			unsigned char *raw = (unsigned char *)&plan;
			bool untouched = true;
			for (size_t i = 0; i < sizeof plan; ++i)
				if (raw[i] != 0xAA) { untouched = false; break; }
			CHECK(untouched);
		}
		TrampExecutableRange one = {0x200000u, 0x1000u};
		CHECK(!tramp_identity_bat_plan_for_ranges(&one, 1, 2, NULL, err, sizeof err));
		memset(&plan, 0xAA, sizeof plan);
		CHECK(!tramp_identity_bat_plan_for_ranges(&one, 0, 2, &plan, err, sizeof err));
		{
			unsigned char *raw = (unsigned char *)&plan;
			bool untouched = true;
			for (size_t i = 0; i < sizeof plan; ++i)
				if (raw[i] != 0xAA) { untouched = false; break; }
			CHECK(untouched);
		}
	}

	/* True BASE-misalignment forcing a LARGER block than the size alone would
	 * need (the case the follow-up review found missing): [0x21f000,0x221000)
	 * is only 0x2000 bytes -- small enough for the 128 KiB minimum block on
	 * size alone -- but its base isn't 128 KiB-aligned (0x21f000 & ~0x1ffff ==
	 * 0x200000) and the range's END (0x221000) falls past that 128 KiB
	 * block's own end (0x220000), so a correct planner must escalate to the
	 * next block size (256 KiB, base rounded down to 0x200000, end 0x240000)
	 * rather than either truncating coverage or picking an undersized block. */
	{
		TrampExecutableRange ranges[1] = { {0x21f000u, 0x2000u} };
		TrampIdentityBatPlan plan;
		memset(&plan, 0, sizeof plan);
		CHECK(tramp_identity_bat_plan_for_ranges(ranges, 1, 2, &plan, err, sizeof err));
		CHECK(plan.n_blocks == 1);
		/* Expected per tramp_identity_bat_for_range()'s own formula: 128 KiB
		 * (bl=0) can't reach end 0x221000 from any 128 KiB-aligned base <=
		 * 0x21f000, so this must escalate to 256 KiB (bl=(0x40000>>17)-1=1,
		 * encoded bl<<2=0x4), aligned_base=0x21f000 & ~0x3ffff == 0x200000. */
		CHECK(plan.batu[0] == (0x200000u | 0x4u | 0x3u));
		CHECK(plan.batl[0] == (0x200000u | 0x2u));
	}
}

int main(void)
{
	test_compressed_prcl_range_parser();
	test_identity_bat_for_range();
	test_identity_bat_plan_for_ranges();
	/* No exact decoded/container bind means no active-family authority. */
	CHECK(!TrampolineLoaderActiveRomIsExactV0227());
	CHECK(!TrampolineLoaderActiveRomIsExactV0224());
	char sha256[65];
	char md5[33];
	rom_identity_sha256_hex(NULL, 0, sha256);
	rom_identity_md5_hex(NULL, 0, md5);
	CHECK(strcmp(sha256, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855") == 0);
	CHECK(strcmp(md5, "d41d8cd98f00b204e9800998ecf8427e") == 0);
	static const uint8_t abc[] = {'a', 'b', 'c'};
	rom_identity_sha256_hex(abc, sizeof abc, sha256);
	rom_identity_md5_hex(abc, sizeof abc, md5);
	CHECK(strcmp(sha256, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0);
	CHECK(strcmp(md5, "900150983cd24fb0d6963f7d28e17f72") == 0);
	static const struct {
		size_t len;
		const char *sha256;
		const char *md5;
	} padding_vectors[] = {
		{55, "9f4390f8d30c2dd92ec9f095b65e2b9ae9b0a925a5258e241c9f1e910f734318",
		     "ef1772b6dff9a122358552954ad0df65"},
		{56, "b35439a4ac6f0948b6d6f9e3c6af0f5f590ce20f1bde7090ef7970686ec6738a",
		     "3b0c8ac703f828b04c6c197006d17218"},
		{63, "7d3e74a05d7db15bce4ad9ec0658ea98e3f06eeecf16b4c6fff2da457ddc2f34",
		     "b06521f39153d618550606be297466d5"},
		{64, "ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb",
		     "014842d480b571495a4a0363793f7367"},
		{65, "635361c48bb9eab14198e76ea8ab7f1a41685d6ad62aa9146d301d4f17eb0ae0",
		     "c743a45e0d2e6a95cb859adae0248435"},
	};
	uint8_t repeated_a[65];
	memset(repeated_a, 'a', sizeof repeated_a);
	for (size_t i = 0; i < sizeof padding_vectors / sizeof padding_vectors[0]; ++i) {
		rom_identity_sha256_hex(repeated_a, padding_vectors[i].len, sha256);
		rom_identity_md5_hex(repeated_a, padding_vectors[i].len, md5);
		CHECK(strcmp(sha256, padding_vectors[i].sha256) == 0);
		CHECK(strcmp(md5, padding_vectors[i].md5) == 0);
	}

	const TrampRomIdentity *v13 = tramp_rom_identity_for_test(TRAMP_ROM_CHECKSUM_V0213);
	const TrampRomIdentity *v21 = tramp_rom_identity_for_test(TRAMP_ROM_CHECKSUM_V0221);
	const TrampRomIdentity *v24 = tramp_rom_identity_for_test(TRAMP_ROM_CHECKSUM_V0224);
	const TrampRomIdentity *v27 = tramp_rom_identity_for_test(TRAMP_ROM_CHECKSUM_V0227);
	const TrampRomIdentity *v27_881 = tramp_rom_identity_for_test(TRAMP_ROM_CHECKSUM_V0227_881);
	const TrampRomIdentity *v28 = tramp_rom_identity_for_test(TRAMP_ROM_CHECKSUM_V0228);
	const TrampRomIdentity *v28_1021 = tramp_rom_identity_for_test(TRAMP_ROM_CHECKSUM_V0228_1021);
	CHECK(v13 != NULL && strcmp(v13->family, "v02.13") == 0);
	CHECK(v21 != NULL && strcmp(v21->family, "v02.21") == 0);
	CHECK(v24 != NULL && strcmp(v24->family, "v02.24") == 0);
	CHECK(v27 != NULL && strcmp(v27->family, "v02.27") == 0);
	CHECK(v27_881 != NULL && strcmp(v27_881->family, "v02.27") == 0);
	CHECK(v28 != NULL && strcmp(v28->family, "v02.28") == 0);
	CHECK(v28_1021 != NULL && strcmp(v28_1021->family, "v02.28") == 0);
	CHECK(strcmp(v13->rom_decoded_sha256, TRAMP_ROM_DECODED_SHA256_V0213) == 0);
	CHECK(strcmp(v24->rom_decoded_sha256, TRAMP_ROM_DECODED_SHA256_V0224) == 0);
	CHECK(strcmp(v27->rom_file_md5, TRAMP_ROM_CONTAINER_MD5_V0227) == 0);
	CHECK(strcmp(v27_881->rom_decoded_sha256, TRAMP_ROM_DECODED_SHA256_V0227_881) == 0);
	CHECK(strcmp(v27_881->rom_file_md5, TRAMP_ROM_CONTAINER_MD5_V0227_881) == 0);
	CHECK(strcmp(v28->rom_decoded_sha256, TRAMP_ROM_DECODED_SHA256_V0228) == 0);
	CHECK(strcmp(v28_1021->rom_decoded_sha256, TRAMP_ROM_DECODED_SHA256_V0228_1021) == 0);
	CHECK(strcmp(v28_1021->rom_file_md5, TRAMP_ROM_CONTAINER_MD5_V0228_1021) == 0);
	CHECK(v13->trampoline_size == TRAMP_ASSET_SIZE_V0213);
	CHECK(v13->trampoline_fnv1a64 == TRAMP_ASSET_FNV1A64_V0213);
	CHECK(v13->post_plan_mirror_fnv1a64 == TRAMP_MIRROR_FNV1A64_V0213);
	CHECK(v13->experimental_128m_pmdt_mirror_fnv1a64 == 0);
	CHECK(tramp_rom_identity_post_plan_mirror_fnv1a64(v13, true) == 0);
	CHECK(v13->trampoline_entry == 0x20bd38u);
	CHECK(v13->launch_r2 == 0x100194u);
	CHECK(v13->shim_entry == 0x20d000u);
	CHECK(v13->toolbox_uses_lzss_property);
	CHECK(v21->trampoline_size == TRAMP_ASSET_SIZE_V0221);
	CHECK(v21->trampoline_fnv1a64 == TRAMP_ASSET_FNV1A64_V0221);
	CHECK(v21->post_plan_mirror_fnv1a64 == TRAMP_MIRROR_FNV1A64_V0221);
	CHECK(tramp_rom_identity_post_plan_mirror_fnv1a64(v21, true) == 0);
	CHECK(v21->trampoline_entry == TRAMP_ENTRY_V0221);
	CHECK(v21->launch_r2 == TRAMP_LAUNCH_R2);
	CHECK(v21->shim_entry == TRAMP_SHIM_ENTRY_V0221);
	CHECK(v21->toolbox_uses_lzss_property);
	CHECK(v24->trampoline_size == TRAMP_ASSET_SIZE_V0224);
	CHECK(tramp_rom_identity_post_plan_mirror_fnv1a64(v24, true) == 0);
	CHECK(!v24->toolbox_uses_lzss_property);
	CHECK(v27->trampoline_fnv1a64 == TRAMP_ASSET_FNV1A64_V0227);
	CHECK(v27->experimental_128m_pmdt_mirror_fnv1a64 ==
	      TRAMP_MIRROR_FNV1A64_V0227_EXPERIMENTAL_128M);
	CHECK(tramp_rom_identity_post_plan_mirror_fnv1a64(v27, false) ==
	      TRAMP_MIRROR_FNV1A64_V0227);
	CHECK(tramp_rom_identity_post_plan_mirror_fnv1a64(v27, true) ==
	      TRAMP_MIRROR_FNV1A64_V0227_EXPERIMENTAL_128M);
	CHECK(v27_881->trampoline_size == TRAMP_ASSET_SIZE_V0227);
	CHECK(v27_881->trampoline_fnv1a64 == TRAMP_ASSET_FNV1A64_V0227);
	CHECK(v27_881->post_plan_mirror_fnv1a64 == TRAMP_MIRROR_FNV1A64_V0227_881);
	CHECK(v27_881->experimental_128m_pmdt_mirror_fnv1a64 == 0);
	CHECK(tramp_rom_identity_post_plan_mirror_fnv1a64(v27_881, false) ==
	      TRAMP_MIRROR_FNV1A64_V0227_881);
	CHECK(tramp_rom_identity_post_plan_mirror_fnv1a64(v27_881, true) == 0);
	CHECK(tramp_rom_identity_post_plan_mirror_fnv1a64(v27_881, false, true) == 0);
	CHECK(tramp_rom_identity_post_plan_mirror_fnv1a64(v28, true) == 0);
	CHECK(tramp_rom_identity_post_plan_mirror_fnv1a64(v28, false, true) ==
	      TRAMP_MIRROR_FNV1A64_V0228_COHERENT_512M);
	CHECK(tramp_rom_identity_post_plan_mirror_fnv1a64(v28, true, true) == 0);
	CHECK(v28_1021->trampoline_size == TRAMP_ASSET_SIZE_V0228);
	CHECK(v28_1021->trampoline_fnv1a64 == TRAMP_ASSET_FNV1A64_V0228);
	CHECK(v28_1021->post_plan_mirror_fnv1a64 == TRAMP_MIRROR_FNV1A64_V0228_1021);
	CHECK(v28_1021->experimental_128m_pmdt_mirror_fnv1a64 == 0);
	CHECK(tramp_rom_identity_post_plan_mirror_fnv1a64(v28_1021, false) ==
	      TRAMP_MIRROR_FNV1A64_V0228_1021);
	CHECK(tramp_rom_identity_post_plan_mirror_fnv1a64(v28_1021, true) == 0);
	CHECK(tramp_rom_identity_post_plan_mirror_fnv1a64(v28_1021, false, true) ==
	      TRAMP_MIRROR_FNV1A64_V0228_1021_COHERENT_512M);
	CHECK(tramp_rom_identity_post_plan_mirror_fnv1a64(v28_1021, true, true) == 0);
	CHECK(tramp_rom_identity_post_plan_mirror_fnv1a64(v27, false, true) == 0);
	CHECK(tramp_rom_identity_post_plan_mirror_fnv1a64(NULL, true) == 0);
	CHECK(v28->trampoline_size == TRAMP_ASSET_SIZE_V0228);
	CHECK(v28->experimental_128m_pmdt_mirror_fnv1a64 == 0);
	CHECK(v28->trampoline_fnv1a64 == TRAMP_ASSET_FNV1A64_V0228);
	CHECK(tramp_rom_identity_for_test(0xb8d0b672u) == v13);
	CHECK(tramp_rom_identity_for_test(0xfd86d120u) == NULL);
	CHECK(tramp_rom_identity_for_test(0) == NULL);
	CHECK(tramp_rom_identity_lookup_exact(NULL, 0, NULL, 0) == NULL);

	const char *checksum_text = getenv("NS_TEST_TRAMP_ROM_CHECKSUM");
	const uint32_t selected_checksum = checksum_text && checksum_text[0] ?
		(uint32_t)strtoul(checksum_text, NULL, 0) : TRAMP_ROM_CHECKSUM_V0227;
	const TrampRomIdentity *selected = tramp_rom_identity_for_test(selected_checksum);
	const bool expect_refused = getenv("NS_TEST_TRAMP_EXPECT_REFUSED") != NULL;
	if (expect_refused)
		CHECK(selected == NULL);
	else
		CHECK(selected != NULL);

	const char *rom_path = getenv("NS_TEST_TRAMP_ROM");
	if (!rom_path || !rom_path[0]) {
		fprintf(stderr, "[SKIP-LOUD] exact ROM identity input absent. Set NS_TEST_TRAMP_ROM "
		        "to the source container matching NS_TEST_TRAMP_ROM_CHECKSUM.\n");
		return 2;
	}
	size_t rom_len = 0;
	uint8_t *rom_container = load_file(rom_path, &rom_len);
	CHECK(rom_container != NULL);
	uint8_t *decoded_rom = (uint8_t *)malloc(ROM_DECODE_SIZE);
	CHECK(decoded_rom != NULL);
	CHECK(decode_rom_image(rom_container, (uint32_t)rom_len,
	                       decoded_rom, ROM_DECODE_SIZE, NULL));
	const TrampRomIdentity *exact = tramp_rom_identity_lookup_exact(
		decoded_rom, ROM_DECODE_SIZE, rom_container, rom_len);
	if (expect_refused) {
		CHECK(exact == NULL);
		free(decoded_rom);
		free(rom_container);
		printf("test_trampoline_loader: %d refusal checks passed for header %08x\n",
		       n_pass, selected_checksum);
		return 0;
	}
	CHECK(exact == selected);
	CHECK(TrampolineLoaderBindRomIdentity(
		decoded_rom, ROM_DECODE_SIZE, rom_container, rom_len) == exact);
	CHECK(TrampolineLoaderActiveRomIsExactV0227() ==
	      (selected_checksum == TRAMP_ROM_CHECKSUM_V0227 ||
	       selected_checksum == TRAMP_ROM_CHECKSUM_V0227_881));
	/* #1151: the v02.24 row carries the same exact-identity authority, and the
	 * families are mutually exclusive -- no ROM may claim more than one family. */
	CHECK(TrampolineLoaderActiveRomIsExactV0224() ==
	      (selected_checksum == TRAMP_ROM_CHECKSUM_V0224));
	CHECK(TrampolineLoaderActiveRomIsExactV0228() ==
	      (selected_checksum == TRAMP_ROM_CHECKSUM_V0228 ||
	       selected_checksum == TRAMP_ROM_CHECKSUM_V0228_1021));
	CHECK(!(TrampolineLoaderActiveRomIsExactV0224() &&
	        TrampolineLoaderActiveRomIsExactV0227()));
	CHECK(!(TrampolineLoaderActiveRomIsExactV0228() &&
	        (TrampolineLoaderActiveRomIsExactV0224() ||
	         TrampolineLoaderActiveRomIsExactV0227())));
	/* A failed full-image admission clears the active row. A prior v02.27 bind
	 * cannot leak authority across a second boot or malformed input. */
	CHECK(TrampolineLoaderBindRomIdentity(NULL, 0, NULL, 0) == NULL);
	CHECK(!TrampolineLoaderActiveRomIsExactV0227());
	CHECK(!TrampolineLoaderActiveRomIsExactV0224());
	CHECK(!TrampolineLoaderActiveRomIsExactV0228());
	CHECK(TrampolineLoaderBindRomIdentity(
		decoded_rom, ROM_DECODE_SIZE, rom_container, rom_len) == exact);
	uint32_t prcl_off = 0, prcl_size = 0;
	int prcl_schema = -1;
	char prcl_err[160] = {0};
	CHECK(rom_parse_compressed_prcl_range(rom_container, rom_len, &prcl_off,
	                                      &prcl_size, &prcl_schema,
	                                      prcl_err, sizeof prcl_err));
	CHECK(prcl_off + prcl_size <= rom_len);
	CHECK(memcmp(rom_container + prcl_off, "prcl", 4) == 0);
	CHECK(prcl_schema == ((selected_checksum == TRAMP_ROM_CHECKSUM_V0213 ||
	                     selected_checksum == TRAMP_ROM_CHECKSUM_V0221) ?
	                     ROM_PRCL_SCHEMA_LZSS : ROM_PRCL_SCHEMA_PARCELS));
	rom_identity_sha256_hex(decoded_rom, ROM_DECODE_SIZE, sha256);
	rom_identity_md5_hex(rom_container, rom_len, md5);
	CHECK(strcmp(sha256, selected->rom_decoded_sha256) == 0);
	CHECK(strcmp(md5, selected->rom_file_md5) == 0);
	decoded_rom[0x100] ^= 1;
	CHECK(tramp_rom_identity_lookup_exact(
		decoded_rom, ROM_DECODE_SIZE, rom_container, rom_len) == NULL);
	decoded_rom[0x100] ^= 1;
	rom_container[rom_len - 1] ^= 1;
	CHECK(tramp_rom_identity_lookup_exact(
		decoded_rom, ROM_DECODE_SIZE, rom_container, rom_len) == NULL);
	rom_container[rom_len - 1] ^= 1;
	CHECK(tramp_rom_identity_lookup_exact(
		decoded_rom, ROM_DECODE_SIZE, rom_container, rom_len - 1) == NULL);
	uint8_t saved_header[4];
	memcpy(saved_header, decoded_rom, sizeof saved_header);
	const uint32_t foreign_header = selected_checksum == TRAMP_ROM_CHECKSUM_V0213 ?
		0xfd86d120u : TRAMP_ROM_CHECKSUM_V0213;
	decoded_rom[0] = (uint8_t)(foreign_header >> 24);
	decoded_rom[1] = (uint8_t)(foreign_header >> 16);
	decoded_rom[2] = (uint8_t)(foreign_header >> 8);
	decoded_rom[3] = (uint8_t)foreign_header;
	CHECK(tramp_rom_identity_lookup_exact(
		decoded_rom, ROM_DECODE_SIZE, rom_container, rom_len) == NULL);
	memcpy(decoded_rom, saved_header, sizeof saved_header);
	free(decoded_rom);
	free(rom_container);
	if (getenv("NS_TEST_TRAMP_IDENTITY_ONLY")) {
		printf("test_trampoline_loader: %d exact-identity checks passed for %s\n",
		       n_pass, selected->family);
		return 0;
	}

	const char *path = getenv(TRAMP_ASSET_ENV);
	if (!path || !path[0]) path = TRAMP_ASSET_DEFAULT_PATH;

	size_t len = 0;
	uint8_t *asset = load_file(path, &len);
	if (!asset) {
		/* Name the PERMANENT source and the exact repair command here, not only
		 * in AGENTS.md section 9 / ASSETS-AND-TOOLING.md. The staged path is
		 * under /tmp, which macOS purges, so this failure is routine in a fresh
		 * worktree -- and without the source path the reader's next step is a
		 * documentation hunt rather than one cp. */
		fprintf(stderr,
		        "[SKIP-LOUD] staged asset '%s' absent (md5 %s).\n"
		        "  This is the A-4 residue: the asset is proprietary and not committed,\n"
		        "  and the staged copy lives under /tmp, which macOS purges.\n"
		        "  PERMANENT SOURCE (not purged): %s\n"
		        "  REPAIR (one command):\n"
		        "    mkdir -p \"$(dirname '%s')\" && cp \"%s\" '%s'\n"
		        "  OR point the test at the permanent source directly:\n"
		        "    %s=\"%s\"\n"
		        "  Provenance: docs/planning/newsheep/ASSETS-AND-TOOLING.md.\n",
		        path, TRAMP_ASSET_MD5,
		        TRAMP_ASSET_PERMANENT_SOURCE,
		        path, TRAMP_ASSET_PERMANENT_SOURCE, path,
		        TRAMP_ASSET_ENV, TRAMP_ASSET_PERMANENT_SOURCE);
		/* FAIL LOUD: T1 G-gate requires the asset. Non-zero exit. */
		return 2;
	}

	/* A-4 integrity. */
	CHECK(len == selected->trampoline_size);
	CHECK(tramp_fnv1a64(asset, len) == selected->trampoline_fnv1a64);
	CHECK(tramp_asset_matches_rom_identity(selected, asset, len));
	CHECK(!tramp_asset_matches_rom_identity(NULL, asset, len));
	CHECK(!tramp_asset_matches_rom_identity(selected, asset, len - 1));
	const bool is_v0228 =
		selected_checksum == TRAMP_ROM_CHECKSUM_V0228 ||
		selected_checksum == TRAMP_ROM_CHECKSUM_V0228_1021;
	if (is_v0228) {
		CHECK(!tramp_asset_matches_rom_identity(v27, asset, len));
	} else {
		CHECK(!tramp_asset_matches_rom_identity(v28, asset, len));
	}

	/* Parse. */
	char err[160] = {0};
	TrampImage img;
	CHECK(tramp_parse_elf(asset, len, &img, err, sizeof err) == 0);
	CHECK(img.entry == selected->trampoline_entry);
	CHECK(img.n_seg == 2);
	TrampExecutableRange owned[TRAMP_MAX_SEG + 1];
	const int owned_count = tramp_boot_executable_ranges(
		&img, selected->shim_entry, owned, TRAMP_MAX_SEG + 1);
	CHECK(owned_count == 2);
	CHECK(owned[0].base == TRAMP_EXEC_VADDR);
	CHECK(owned[0].size != 0);
	CHECK(owned[1].base == selected->shim_entry);
	CHECK(owned[1].size == 0x1000u);

	/* Identify the data + exec segments by vaddr (file order is exec-first). */
	const TrampSeg *data = NULL, *exec = NULL;
	for (int i = 0; i < img.n_seg; i++) {
		if (img.seg[i].vaddr == TRAMP_DATA_VADDR) data = &img.seg[i];
		if (img.seg[i].vaddr == TRAMP_EXEC_VADDR) exec = &img.seg[i];
	}
	CHECK(data != NULL);
	CHECK(exec != NULL);
	const uint32_t expected_data_filesz = selected_checksum == TRAMP_ROM_CHECKSUM_V0213 ?
		0x5438u : (selected_checksum == TRAMP_ROM_CHECKSUM_V0221 ? 0x5bd8u :
		 (is_v0228 ? 0x6c08u : TRAMP_DATA_FILESZ));
	const uint32_t expected_data_memsz = selected_checksum == TRAMP_ROM_CHECKSUM_V0213 ?
		0x164e8u : (selected_checksum == TRAMP_ROM_CHECKSUM_V0221 ? 0x17200u :
		 (is_v0228 ? 0x19968u : TRAMP_DATA_MEMSZ));
	const uint32_t expected_exec_filesz = selected_checksum == TRAMP_ROM_CHECKSUM_V0213 ?
		0xcd78u : (selected_checksum == TRAMP_ROM_CHECKSUM_V0221 ? 0xdfd8u :
		 TRAMP_EXEC_FILESZ);
	CHECK(data->filesz == expected_data_filesz);
	CHECK(data->memsz  == expected_data_memsz);
	CHECK(data->flags  == 6);  /* PF_R|PF_W */
	CHECK(exec->filesz == expected_exec_filesz);
	CHECK(exec->memsz  == expected_exec_filesz);
	CHECK(exec->flags  == 5);  /* PF_R|PF_X */

	/* Place into a poisoned mock aperture (0xAA) to prove BSS is actively zeroed. */
	size_t ram_size = TRAMP_EXEC_VADDR + expected_exec_filesz + 0x1000;
	g_ram = (uint8_t *)malloc(ram_size);
	memset(g_ram, 0xAA, ram_size);
	CHECK(tramp_place_image(asset, len, &img, mock_xlate, NULL,
	                        (uint32_t)ram_size, err, sizeof err) == 0);

	/* Data segment: file bytes byte-identical, BSS tail zeroed. */
	CHECK(memcmp(g_ram + TRAMP_DATA_VADDR, asset + data->off, data->filesz) == 0);
	for (uint32_t i = expected_data_filesz; i < expected_data_memsz; i++)
		CHECK(g_ram[TRAMP_DATA_VADDR + i] == 0x00);
	/* Byte just past the data memsz must be untouched poison (no overrun). */
	CHECK(g_ram[TRAMP_DATA_VADDR + expected_data_memsz] == 0xAA);

	/* Exec segment: byte-identical, no BSS (memsz == filesz). */
	CHECK(memcmp(g_ram + TRAMP_EXEC_VADDR, asset + exec->off, exec->filesz) == 0);
	CHECK(g_ram[TRAMP_EXEC_VADDR + expected_exec_filesz] == 0xAA);

	/* Stop-rule #6: refuse rather than relocate when the aperture is too small. */
	char err2[160] = {0};
	CHECK(tramp_place_image(asset, len, &img, mock_xlate, NULL,
	                        TRAMP_EXEC_VADDR, err2, sizeof err2) < 0);

	free(g_ram);
	free(asset);
	printf("test_trampoline_loader: %d checks passed (asset '%s')\n", n_pass, path);
	return 0;
}
