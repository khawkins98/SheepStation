/*
 *  trampoline_loader.cpp - NS_M18 Stage 2b, T1: staged-asset MacOS.elf loader
 *
 *  See include/trampoline_loader.h for the contract + the asset/ROM manifest.
 *
 *  Two layers:
 *    (1) a pure ELF parse/place and exact-ROM identity core, no emulator
 *        dependency, exercised standalone by test_trampoline_loader.cpp;
 *    (2) the remaining emulator-facing wrapper, boot-latched behind
 *        NS_M18_TRAMPOLINE + MachineProfileIsNewWorld() + the exact #391
 *        ROM/Trampoline admission manifest, then places it via Mac2HostAddr.
 *        Compiled out of the standalone test build.
 *
 *  T1 ONLY loads + zero-fills BSS. NO relocation off vaddrs (ET_EXEC; the PIC
 *  entry stub self-relocates - Stop-rule #6). Registers/jump are T3.
 */

#include "trampoline_loader.h"
#include "fresh_placement_history.hpp"
#include "rom_decode.hpp"
#include "rom_identity_digest.hpp"

#include <stdio.h>
#include <string.h>

/* ELF constants (32-bit big-endian PPC). */
#define ET_EXEC      2
#define EM_PPC       20
#define PT_LOAD      1
#define ELFCLASS32   1
#define ELFDATA2MSB  2

static inline uint16_t be16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }
static inline uint32_t be32(const uint8_t *p) {
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static int fail(char *err, size_t errsz, const char *msg)
{
	if (err && errsz) { strncpy(err, msg, errsz - 1); err[errsz - 1] = 0; }
	return -1;
}

uint64_t tramp_fnv1a64(const uint8_t *p, size_t n)
{
	uint64_t h = 0xcbf29ce484222325ULL;
	for (size_t i = 0; i < n; i++) {
		h ^= p[i];
		h *= 0x100000001b3ULL;
	}
	return h;
}

static const TrampRomIdentity *tramp_rom_identities(size_t *count)
{
	static const TrampRomIdentity identities[] = {
		{TRAMP_ROM_CHECKSUM_V0213, "v02.13", TRAMP_ROM_DECODED_SHA256_V0213,
		 TRAMP_ROM_CONTAINER_MD5_V0213,
		 TRAMP_ASSET_SIZE_V0213, TRAMP_ASSET_FNV1A64_V0213,
		 TRAMP_MIRROR_FNV1A64_V0213, 0, 0x0020bd38u, 0x00100194u, 0x0020d000u, true},
		{TRAMP_ROM_CHECKSUM_V0221, "v02.21", TRAMP_ROM_DECODED_SHA256_V0221,
		 TRAMP_ROM_CONTAINER_MD5_V0221,
		 TRAMP_ASSET_SIZE_V0221, TRAMP_ASSET_FNV1A64_V0221,
		 TRAMP_MIRROR_FNV1A64_V0221, 0, TRAMP_ENTRY_V0221, TRAMP_LAUNCH_R2,
		 TRAMP_SHIM_ENTRY_V0221, true},
		{TRAMP_ROM_CHECKSUM_V0224, "v02.24", TRAMP_ROM_DECODED_SHA256_V0224,
		 TRAMP_ROM_CONTAINER_MD5_V0224,
		 TRAMP_ASSET_SIZE_V0224, TRAMP_ASSET_FNV1A64_V0224,
		 TRAMP_MIRROR_FNV1A64_V0224, 0, TRAMP_ENTRY, TRAMP_LAUNCH_R2, TRAMP_SHIM_ENTRY, false},
		{TRAMP_ROM_CHECKSUM_V0227, "v02.27", TRAMP_ROM_DECODED_SHA256_V0227,
		 TRAMP_ROM_CONTAINER_MD5_V0227,
		 TRAMP_ASSET_SIZE_V0227, TRAMP_ASSET_FNV1A64_V0227,
		 TRAMP_MIRROR_FNV1A64_V0227, TRAMP_MIRROR_FNV1A64_V0227_EXPERIMENTAL_128M,
		 TRAMP_ENTRY, TRAMP_LAUNCH_R2, TRAMP_SHIM_ENTRY, false},
		{TRAMP_ROM_CHECKSUM_V0227_881, "v02.27", TRAMP_ROM_DECODED_SHA256_V0227_881,
		 TRAMP_ROM_CONTAINER_MD5_V0227_881,
		 TRAMP_ASSET_SIZE_V0227, TRAMP_ASSET_FNV1A64_V0227,
		 TRAMP_MIRROR_FNV1A64_V0227_881, 0,
		 TRAMP_ENTRY, TRAMP_LAUNCH_R2, TRAMP_SHIM_ENTRY, false},
		{TRAMP_ROM_CHECKSUM_V0228, "v02.28", TRAMP_ROM_DECODED_SHA256_V0228,
		 TRAMP_ROM_CONTAINER_MD5_V0228,
		 TRAMP_ASSET_SIZE_V0228, TRAMP_ASSET_FNV1A64_V0228,
		 TRAMP_MIRROR_FNV1A64_V0228, 0, TRAMP_ENTRY, TRAMP_LAUNCH_R2, TRAMP_SHIM_ENTRY, false},
		{TRAMP_ROM_CHECKSUM_V0228_1021, "v02.28", TRAMP_ROM_DECODED_SHA256_V0228_1021,
		 TRAMP_ROM_CONTAINER_MD5_V0228_1021,
		 TRAMP_ASSET_SIZE_V0228, TRAMP_ASSET_FNV1A64_V0228,
		 TRAMP_MIRROR_FNV1A64_V0228_1021, 0, TRAMP_ENTRY, TRAMP_LAUNCH_R2, TRAMP_SHIM_ENTRY, false},
	};
	*count = sizeof(identities) / sizeof(identities[0]);
	return identities;
}

static const TrampRomIdentity *tramp_rom_identity_v0227_row(void)
{
	size_t count = 0;
	const TrampRomIdentity *identities = tramp_rom_identities(&count);
	for (size_t i = 0; i < count; ++i)
		if (identities[i].rom_checksum == TRAMP_ROM_CHECKSUM_V0227 &&
		    strcmp(identities[i].family, "v02.27") == 0 &&
		    strcmp(identities[i].rom_decoded_sha256,
		           TRAMP_ROM_DECODED_SHA256_V0227) == 0 &&
		    strcmp(identities[i].rom_file_md5,
		           TRAMP_ROM_CONTAINER_MD5_V0227) == 0)
			return &identities[i];
	return NULL;
}

static const TrampRomIdentity *tramp_rom_identity_v0227_881_row(void)
{
	size_t count = 0;
	const TrampRomIdentity *identities = tramp_rom_identities(&count);
	for (size_t i = 0; i < count; ++i)
		if (identities[i].rom_checksum == TRAMP_ROM_CHECKSUM_V0227_881 &&
		    strcmp(identities[i].family, "v02.27") == 0 &&
		    strcmp(identities[i].rom_decoded_sha256,
		           TRAMP_ROM_DECODED_SHA256_V0227_881) == 0 &&
		    strcmp(identities[i].rom_file_md5,
		           TRAMP_ROM_CONTAINER_MD5_V0227_881) == 0)
			return &identities[i];
	return NULL;
}

/* v02.24 twin of the row lookup above.  Same closed-table discipline: every
 * identity field must agree, so a partially matching or copied row can never
 * become the canonical object. */
static const TrampRomIdentity *tramp_rom_identity_v0224_row(void)
{
	size_t count = 0;
	const TrampRomIdentity *identities = tramp_rom_identities(&count);
	for (size_t i = 0; i < count; ++i)
		if (identities[i].rom_checksum == TRAMP_ROM_CHECKSUM_V0224 &&
		    strcmp(identities[i].family, "v02.24") == 0 &&
		    strcmp(identities[i].rom_decoded_sha256,
		           TRAMP_ROM_DECODED_SHA256_V0224) == 0 &&
		    strcmp(identities[i].rom_file_md5,
		           TRAMP_ROM_CONTAINER_MD5_V0224) == 0)
			return &identities[i];
	return NULL;
}

static const TrampRomIdentity *tramp_rom_identity_v0228_row(void)
{
	size_t count = 0;
	const TrampRomIdentity *identities = tramp_rom_identities(&count);
	for (size_t i = 0; i < count; ++i)
		if (identities[i].rom_checksum == TRAMP_ROM_CHECKSUM_V0228 &&
		    strcmp(identities[i].family, "v02.28") == 0 &&
		    strcmp(identities[i].rom_decoded_sha256,
		           TRAMP_ROM_DECODED_SHA256_V0228) == 0 &&
		    strcmp(identities[i].rom_file_md5,
		           TRAMP_ROM_CONTAINER_MD5_V0228) == 0)
			return &identities[i];
	return NULL;
}

static const TrampRomIdentity *tramp_rom_identity_v0228_1021_row(void)
{
	size_t count = 0;
	const TrampRomIdentity *identities = tramp_rom_identities(&count);
	for (size_t i = 0; i < count; ++i)
		if (identities[i].rom_checksum == TRAMP_ROM_CHECKSUM_V0228_1021 &&
		    strcmp(identities[i].family, "v02.28") == 0 &&
		    strcmp(identities[i].rom_decoded_sha256,
		           TRAMP_ROM_DECODED_SHA256_V0228_1021) == 0 &&
		    strcmp(identities[i].rom_file_md5,
		           TRAMP_ROM_CONTAINER_MD5_V0228_1021) == 0)
			return &identities[i];
	return NULL;
}

const TrampRomIdentity *tramp_rom_identity_lookup_exact(
	const uint8_t *decoded_rom, size_t decoded_size,
	const uint8_t *rom_container, size_t container_size)
{
	if (decoded_rom == NULL || decoded_size != 0x400000 ||
	    rom_container == NULL || container_size == 0)
		return NULL;
	const uint32_t rom_checksum = be32(decoded_rom);
	char decoded_sha256[65];
	char container_md5[33];
	rom_identity_sha256_hex(decoded_rom, decoded_size, decoded_sha256);
	rom_identity_md5_hex(rom_container, container_size, container_md5);
	size_t count = 0;
	const TrampRomIdentity *identities = tramp_rom_identities(&count);
	for (size_t i = 0; i < count; ++i) {
		if (identities[i].rom_checksum == rom_checksum &&
		    strcmp(identities[i].rom_decoded_sha256, decoded_sha256) == 0 &&
		    strcmp(identities[i].rom_file_md5, container_md5) == 0)
			return &identities[i];
	}
	return NULL;
}

#ifdef TRAMPOLINE_LOADER_STANDALONE_TEST
const TrampRomIdentity *tramp_rom_identity_for_test(uint32_t rom_checksum)
{
	size_t count = 0;
	const TrampRomIdentity *identities = tramp_rom_identities(&count);
	for (size_t i = 0; i < count; ++i)
		if (identities[i].rom_checksum == rom_checksum)
			return &identities[i];
	return NULL;
}
#endif

bool tramp_asset_matches_rom_identity(const TrampRomIdentity *identity,
	                                  const uint8_t *asset, size_t len)
{
	return identity != NULL && asset != NULL && len == identity->trampoline_size &&
	       tramp_fnv1a64(asset, len) == identity->trampoline_fnv1a64;
}

/* Bound only by TrampolineLoaderBindRomIdentity(). In production that function
 * receives the complete unmodified decoded/container pair from PatchROM(); no
 * header-only or caller-constructed identity can assign this pointer. */
static const TrampRomIdentity *g_active_rom_identity = NULL;
/* #3256: whether TrampolineLoaderBindRomIdentity has run, so a caller can tell "identity not
 * bound yet" from "bound, but not an exact catalogued ROM" (both leave the pointer NULL). */
static bool g_rom_identity_bound = false;

#ifndef TRAMPOLINE_LOADER_STANDALONE_TEST
static int  g_gate = -1;        /* boot-latched gate (-1 unresolved) */
static bool g_loader_ran = false;
static TrampExecutableRange g_loader_exec_ranges[TRAMP_MAX_SEG + 1];
static int g_loader_exec_range_count = 0;
/* #1078: ALL placed PT_LOAD ranges (executable AND data/bss), not just the
 * PF_X subset g_loader_exec_ranges tracks. A launch-time identity-BAT producer
 * needs the writable data segment's [vaddr,vaddr+memsz) too (the CHRP entry's
 * own PIC prologue reads its TOC/SDA pointer table from there before it does
 * anything else), and that range is otherwise dropped on the floor once the
 * local TrampImage in TrampolineLoaderRun() goes out of scope. */
static TrampExecutableRange g_loader_all_ranges[TRAMP_MAX_SEG];
static int g_loader_all_range_count = 0;
#endif

const TrampRomIdentity *TrampolineLoaderBindRomIdentity(
	const uint8_t *decoded_rom, size_t decoded_size,
	const uint8_t *rom_container, size_t container_size)
{
	newsheep::placement::history().bind_rom();
	g_rom_identity_bound = true;
	g_active_rom_identity = tramp_rom_identity_lookup_exact(
		decoded_rom, decoded_size, rom_container, container_size);
#ifndef TRAMPOLINE_LOADER_STANDALONE_TEST
	/* PatchROM binds before the first gate query. Resetting the latch here also
	 * makes an accidental second boot in one process fail from the new identity
	 * rather than reuse the previous decision. */
	g_gate = -1;
	g_loader_ran = false;
	g_loader_exec_range_count = 0;
	g_loader_all_range_count = 0;
#endif
	return g_active_rom_identity;
}

bool TrampolineLoaderActiveRomIsExactV0227(void)
{
	/* Pointer equality is intentional. Both rows are private exact entries
	 * sharing bit-identical Trampoline ELF and v02.27 NanoKernel payloads. */
	return g_active_rom_identity != NULL &&
	       (g_active_rom_identity == tramp_rom_identity_v0227_row() ||
	        g_active_rom_identity == tramp_rom_identity_v0227_881_row());
}

bool TrampolineLoaderActiveRomIsExactV0224(void)
{
	/* Pointer equality, exactly as for v02.27: the only production assignment
	 * of g_active_rom_identity is the full decoded-SHA-256/container-MD5
	 * lookup, so this cannot be satisfied by a header word or a copied row. */
	return g_active_rom_identity != NULL &&
	       g_active_rom_identity == tramp_rom_identity_v0224_row();
}

bool TrampolineLoaderRomIdentityBound(void)
{
    return g_rom_identity_bound;
}

bool TrampolineLoaderActiveRomIsExactV0228(void)
{
    return g_active_rom_identity != NULL &&
        (g_active_rom_identity == tramp_rom_identity_v0228_row() ||
         g_active_rom_identity == tramp_rom_identity_v0228_1021_row());
}

uint32_t TrampolineLoaderShimEntry(void)
{
	return g_active_rom_identity != NULL ?
		g_active_rom_identity->shim_entry : TRAMP_SHIM_ENTRY;
}

int tramp_parse_elf(const uint8_t *elf, size_t size, TrampImage *out,
                    char *err, size_t errsz)
{
	if (!elf || !out)
		return fail(err, errsz, "null argument");
	if (size < 52)
		return fail(err, errsz, "file too small for ELF header");
	if (!(elf[0] == 0x7f && elf[1] == 'E' && elf[2] == 'L' && elf[3] == 'F'))
		return fail(err, errsz, "bad ELF magic");
	if (elf[4] != ELFCLASS32)
		return fail(err, errsz, "not ELFCLASS32");
	if (elf[5] != ELFDATA2MSB)
		return fail(err, errsz, "not big-endian (ELFDATA2MSB)");

	uint16_t e_type      = be16(elf + 16);
	uint16_t e_machine   = be16(elf + 18);
	uint32_t e_entry     = be32(elf + 24);
	uint32_t e_phoff     = be32(elf + 28);
	uint16_t e_phentsize = be16(elf + 42);
	uint16_t e_phnum     = be16(elf + 44);

	if (e_type != ET_EXEC)
		return fail(err, errsz, "not ET_EXEC");
	if (e_machine != EM_PPC)
		return fail(err, errsz, "not EM_PPC");
	if (e_phentsize < 32)
		return fail(err, errsz, "phentsize too small");

	memset(out, 0, sizeof(*out));
	out->entry = e_entry;

	for (uint16_t i = 0; i < e_phnum; i++) {
		size_t o = (size_t)e_phoff + (size_t)i * e_phentsize;
		if (o + 32 > size)
			return fail(err, errsz, "program header out of bounds");
		const uint8_t *ph = elf + o;
		uint32_t p_type   = be32(ph + 0);
		if (p_type != PT_LOAD)
			continue;
		if (out->n_seg >= TRAMP_MAX_SEG)
			return fail(err, errsz, "too many PT_LOAD segments");
		TrampSeg *s = &out->seg[out->n_seg++];
		s->off    = be32(ph + 4);
		s->vaddr  = be32(ph + 8);
		s->filesz = be32(ph + 16);
		s->memsz  = be32(ph + 20);
		s->flags  = be32(ph + 24);
		if ((size_t)s->off + s->filesz > size)
			return fail(err, errsz, "PT_LOAD filesz exceeds file");
		if (s->memsz < s->filesz)
			return fail(err, errsz, "PT_LOAD memsz < filesz");
	}
	if (out->n_seg == 0)
		return fail(err, errsz, "no PT_LOAD segments");
	return 0;
}

/* #1078 (docs/newworld-boot/I1078-CHRP-LAUNCH-TRANSLATION-ORACLE-CAPTURE.md):
 * a self-authored, real-mode-identity PPC BAT pair (BEPI==BRPN) covering
 * [base, base+size) exactly.
 *
 * WHY this exists: the QEMU/OpenBIOS oracle at the CHRP entry `0x0020f078`
 * resolves via a hash/PTE route (Task-0 doc), but replicating that exact route
 * would mean constructing a real HTAB in guest RAM - a much larger, more
 * OpenBIOS-specific change. A real-mode-identity BAT is architecturally the
 * simplest alternative already fully supported by the same validated engine
 * (`paged_mmu_walk_instruction()`'s `TranslationRoute::Bat` case) and was
 * confirmed outcome-equivalent for THIS binary before being built: a
 * whole-image capstone opcode census of the Trampoline ELF found zero
 * `mfsr`/`mfsrin`/`mfibat*`/`mfdbat*`/`mfsdr1` instructions anywhere, and the
 * image's one `rfi` (the MMU-off transition) is preceded only by BAT/SR/SDR1
 * *writes*, never reads - so no guest code can observe (or care) that the
 * route is BAT rather than hash/PTE.
 *
 * PPC BAT block sizes are powers of 2 from 128 KiB (TRAMP_BAT_MIN_BLOCK) to
 * 256 MiB (TRAMP_BAT_MAX_BLOCK), and the block's physical base must itself be
 * aligned to the block size (BEPI/BRPN low bits below the block are the BAT's
 * address-match mask, not part of the base - see BAT_BEPI/BAT_BL in
 * paged_mmu_live.cpp and data_bat_address_match() in paged_mmu.cpp, which
 * this function's encoding must and does match exactly). This walks block
 * sizes from the architectural minimum upward and stops at the smallest one
 * whose block-aligned-down base still covers the whole requested range - it
 * NEVER coerces the range to fit (a range spanning >256 MiB, or one no valid
 * block size can cover, is refused, not silently truncated or rounded).
 *
 * WIMG=0 (cacheable, not guarded - this is ordinary boot RAM, not MMIO) and
 * PP=2 (read/write for both key values - paged_mmu.cpp's data_bat_permission)
 * match the oracle's own PP=2 semantics (Task-0 doc S2). Vs=Vp=1 (both
 * validity bits) is legal PPC BAT state, but is NOT required by the
 * privilege level actually active when this BAT is consulted: the publisher
 * (s2b_publish_trampoline_launch_translation(), sheepshaver_glue.cpp) sets
 * MSR PR=0 (supervisor) for this exact launch, so Vs alone would already
 * match every fetch/access at that privilege level - Vp is redundant here.
 * (An earlier version of this comment justified Vp by citing the COLD CPU's
 * PR=1 in the pre-launch 0xf072 MSR from ppc-cpu.cpp's init_registers() - but
 * that MSR is never the one active when this BAT is used, since the
 * publisher always overwrites it to PR=0 first; that justification was
 * stale.) Vs=Vp=1 is kept anyway because it is simple and strictly more
 * permissive than Vs alone, not because Vp is load-bearing for this fix. */
#define TRAMP_BAT_MIN_BLOCK 0x00020000u   /* 128 KiB */
#define TRAMP_BAT_MAX_BLOCK 0x10000000u   /* 256 MiB */

/* Shared sizing core: finds the smallest valid architectural BAT block whose
 * block-aligned base covers [base, base+size). Both tramp_identity_bat_for_
 * range() (the encoded batu/batl a caller programs into hardware) and
 * tramp_identity_bat_plan_for_ranges()'s overlap preflight (which needs the
 * plain block base/size, not the encoded bitfields) go through this so the
 * two can never disagree about what a range actually rounds up to. */
static bool tramp_identity_bat_block_extent(uint32_t base, uint32_t size,
                                             uint32_t *out_block_base,
                                             uint32_t *out_block_size)
{
	if (size == 0)
		return false;
	uint64_t end = (uint64_t)base + (uint64_t)size;
	if (end > 0x100000000ULL)
		return false;   /* range wraps past the 4 GiB top - refuse, never coerce */
	for (uint32_t block = TRAMP_BAT_MIN_BLOCK; block <= TRAMP_BAT_MAX_BLOCK; block <<= 1) {
		uint32_t aligned_base = base & ~(block - 1);
		uint64_t aligned_end = (uint64_t)aligned_base + (uint64_t)block;
		if (aligned_end < end)
			continue;    /* this block size, aligned down, still doesn't reach the end */
		*out_block_base = aligned_base;
		*out_block_size = block;
		return true;
	}
	return false;   /* no valid PPC BAT block (<=256 MiB) can cover this range */
}

bool tramp_identity_bat_for_range(uint32_t base, uint32_t size,
                                   uint32_t *out_batu, uint32_t *out_batl)
{
	if (!out_batu || !out_batl)
		return false;
	uint32_t aligned_base = 0, block = 0;
	if (!tramp_identity_bat_block_extent(base, size, &aligned_base, &block))
		return false;
	uint32_t bl = (block >> 17) - 1u;   /* block = (BL+1) * 128 KiB */
	*out_batu = aligned_base | (bl << 2) | 0x3u;   /* BEPI | BL | Vs=1 | Vp=1 */
	*out_batl = aligned_base | 0x2u;               /* BRPN==BEPI (identity) | WIMG=0 | PP=2 */
	return true;
}

/* #1078 fix (architecture-review finding #1/#2): see trampoline_loader.h for
 * the fail-closed contract. Two passes over the input: (1) size every range,
 * refusing immediately (before touching any state) on the first sizing
 * failure or a range count above max_pairs; (2) pairwise-check every sized
 * block's [block_base, block_base+block_size) extent against every other for
 * overlap, refusing immediately on the first collision found. Only after BOTH
 * passes succeed does this fill out_plan - so a caller that checks the return
 * value can never observe a partially-populated plan. */
bool tramp_identity_bat_plan_for_ranges(const TrampExecutableRange *ranges,
                                         int n_ranges, int max_pairs,
                                         TrampIdentityBatPlan *out_plan,
                                         char *err, size_t errsz)
{
	/* NOTE: fail() returns -1 (an int failure code for tramp_parse_elf()'s
	 * family of callers) - never `return fail(...)` directly from a bool
	 * function, since (bool)(-1) == true and would invert every refusal
	 * below into a false "success". Call fail() for its message side effect,
	 * then explicitly `return false`. */
	if (!ranges || !out_plan) {
		fail(err, errsz, "null argument");
		return false;
	}
	if (n_ranges <= 0) {
		fail(err, errsz, "no ranges to plan");
		return false;
	}
	if (max_pairs > TRAMP_IDENTITY_BAT_MAX_PLAN)
		max_pairs = TRAMP_IDENTITY_BAT_MAX_PLAN;
	if (n_ranges > max_pairs) {
		char msg[160];
		snprintf(msg, sizeof msg,
		         "%d placed ranges exceed the %d available BAT pairs - "
		         "refusing rather than silently covering only the first %d",
		         n_ranges, max_pairs, max_pairs);
		fail(err, errsz, msg);
		return false;
	}

	uint32_t block_base[TRAMP_IDENTITY_BAT_MAX_PLAN];
	uint32_t block_size[TRAMP_IDENTITY_BAT_MAX_PLAN];
	uint32_t batu[TRAMP_IDENTITY_BAT_MAX_PLAN];
	uint32_t batl[TRAMP_IDENTITY_BAT_MAX_PLAN];

	for (int i = 0; i < n_ranges; ++i) {
		if (!tramp_identity_bat_block_extent(ranges[i].base, ranges[i].size,
		                                      &block_base[i], &block_size[i]) ||
		    !tramp_identity_bat_for_range(ranges[i].base, ranges[i].size,
		                                   &batu[i], &batl[i])) {
			char msg[160];
			snprintf(msg, sizeof msg,
			         "range %d base=0x%08x size=0x%x has no valid single-BAT "
			         "covering block (>256 MiB, zero-size, or wraps 4 GiB)",
			         i, ranges[i].base, ranges[i].size);
			fail(err, errsz, msg);
			return false;
		}
	}

	for (int i = 0; i < n_ranges; ++i) {
		uint64_t i_end = (uint64_t)block_base[i] + block_size[i];
		for (int j = i + 1; j < n_ranges; ++j) {
			uint64_t j_end = (uint64_t)block_base[j] + block_size[j];
			bool overlap = (uint64_t)block_base[i] < j_end &&
			               (uint64_t)block_base[j] < i_end;
			if (overlap) {
				char msg[256];
				snprintf(msg, sizeof msg,
				         "rounded BAT blocks for range %d [0x%08x,0x%08x) and "
				         "range %d [0x%08x,0x%08x) OVERLAP (raw ranges: "
				         "[0x%08x,0x%08x) and [0x%08x,0x%08x)) - refusing to "
				         "publish any BAT for this asset (PPC BAT overlap is "
				         "undefined behavior)",
				         i, block_base[i], (uint32_t)i_end,
				         j, block_base[j], (uint32_t)j_end,
				         ranges[i].base, ranges[i].base + ranges[i].size,
				         ranges[j].base, ranges[j].base + ranges[j].size);
				fail(err, errsz, msg);
				return false;
			}
		}
	}

	for (int i = 0; i < n_ranges; ++i) {
		out_plan->batu[i] = batu[i];
		out_plan->batl[i] = batl[i];
	}
	out_plan->n_blocks = n_ranges;
	return true;
}

int tramp_boot_executable_ranges(const TrampImage *img, uint32_t shim_entry,
                                  TrampExecutableRange *out, int capacity)
{
	if (!img || !out || capacity <= 0)
		return 0;
	int n = 0;
	for (int i = 0; i < img->n_seg && n < capacity; ++i) {
		if ((img->seg[i].flags & 1u) == 0 || img->seg[i].memsz == 0)
			continue;
		out[n].base = img->seg[i].vaddr;
		out[n++].size = img->seg[i].memsz;
	}
	if (shim_entry && n < capacity) {
		out[n].base = shim_entry;
		out[n++].size = 0x1000u;
	}
	return n;
}

int tramp_place_image(const uint8_t *elf, size_t size, const TrampImage *img,
                      tramp_xlate_fn xlate, void *ctx, uint32_t aperture_top,
                      char *err, size_t errsz)
{
	newsheep::placement::History::LoadAttempt history_attempt;
	if (!elf || !img || !xlate)
		return fail(err, errsz, "null argument");

	/* Pre-flight: every placed range must end at or below the aperture top.
	 * Refuse BEFORE writing anything (no partial placement on overflow). */
	for (int i = 0; i < img->n_seg; i++) {
		const TrampSeg *s = &img->seg[i];
		uint32_t end = s->vaddr + s->memsz;     /* memsz >= filesz, checked at parse */
		if (end < s->vaddr)                      /* wrap */
			return fail(err, errsz, "PT_LOAD vaddr+memsz wraps");
		if (end > aperture_top)
			return fail(err, errsz, "PT_LOAD exceeds guest RAM aperture");
		if ((size_t)s->off + s->filesz > size)
			return fail(err, errsz, "PT_LOAD filesz exceeds file");
	}

	for (int i = 0; i < img->n_seg; i++) {
		const TrampSeg *s = &img->seg[i];
		uint8_t *dst = xlate(s->vaddr, ctx);
		if (!dst)
			return fail(err, errsz, "guest translation returned NULL");
		if (s->filesz)
			memcpy(dst, elf + s->off, s->filesz);
		if (s->memsz > s->filesz)
			memset(dst + s->filesz, 0, s->memsz - s->filesz);   /* BSS tail */
		// Record the exact pointer used, full memsz and original ELF rights.
		// The attempt publishes only after every original copy succeeds.
		history_attempt.copied(*s, dst);
	}
	history_attempt.complete();
	return 0;
}

/* ================================================================== *
 *  Emulator-facing wrapper.                                          *
 * ================================================================== */

#ifndef TRAMPOLINE_LOADER_STANDALONE_TEST

#include <stdlib.h>

#include "sysdeps.h"
#include "cpu_emulation.h"      /* Mac2HostAddr, ROMBaseHost, RAMBase, RAMSize */
#include "machine_profile.h"    /* MachineProfileIsNewWorld */
#include "prefs.h"              /* PrefsFindString("rom") - faithful-default ROM path */

static inline uint8_t *tramp_mac2host(uint32_t addr, void * /*ctx*/)
{
	return Mac2HostAddr(addr);
}

uint32_t TrampolineLoaderEntry(void)
{
	return g_active_rom_identity != NULL ?
		g_active_rom_identity->trampoline_entry : TRAMP_ENTRY;
}

uint32_t TrampolineLoaderLaunchR2(void)
{
	return g_active_rom_identity != NULL ?
		g_active_rom_identity->launch_r2 : TRAMP_LAUNCH_R2;
}


bool TrampolineToolboxUsesLzssProperty(void)
{
	return g_active_rom_identity != NULL &&
	       g_active_rom_identity->toolbox_uses_lzss_property;
}

bool TrampolineLoaderGateEnabled(void)
{
	if (g_gate < 0) {
		// Frontier gate: default-ON for NewWorld (HEAVY trajectory); explicit env (incl. =0) wins.
		if (!MachineFrontierGate("NS_M18_TRAMPOLINE")) {
			g_gate = 0;                         /* inert (paravirtual, or explicit NS_M18_TRAMPOLINE=0) */
		} else {
			/* A-1 / #391: the exact decoded-ROM identity selects the exact
			 * Trampoline manifest.  This is deliberately a closed table; it is
			 * never a version range or operator override. */
			uint32_t rom_cksum = ((uint32_t)ROMBaseHost[0] << 24) |
			                     ((uint32_t)ROMBaseHost[1] << 16) |
			                     ((uint32_t)ROMBaseHost[2] << 8)  |
			                      (uint32_t)ROMBaseHost[3];
			const TrampRomIdentity *identity = g_active_rom_identity;
			if (identity != NULL && identity->rom_checksum != rom_cksum)
				identity = NULL;
			if (identity == NULL) {
				fprintf(stderr,
				        "[S2B-ROM-UNSUPPORTED] loaded NewWorld ROM header=%08x does not "
				        "match a complete decoded-SHA-256/container-MD5 identity in the "
				        "v02.13/v02.21/v02.24/v02.27/v02.28 admission manifest - "
				        "REFUSING to launch (Stop-rule #12)\n", rom_cksum);
				g_gate = 0;
			} else {
				fprintf(stderr,
				        "[S2B-ROM-ADMITTED] family=%s header=%08x decoded-sha256=%s "
				        "ROM-file-md5=%s Trampoline-bytes=%u\n", identity->family,
				        identity->rom_checksum, identity->rom_decoded_sha256,
				        identity->rom_file_md5, identity->trampoline_size);
				g_gate = 1;
			}
		}
	}
	return g_gate != 0;
}

static uint8_t *read_asset(const char *path, size_t *out_len, char *err, size_t errsz)
{
	FILE *f = fopen(path, "rb");
	if (!f) { fail(err, errsz, "cannot open asset"); return NULL; }
	if (fseek(f, 0, SEEK_END) != 0) { fclose(f); fail(err, errsz, "seek failed"); return NULL; }
	long sz = ftell(f);
	if (sz < 0) { fclose(f); fail(err, errsz, "tell failed"); return NULL; }
	rewind(f);
	uint8_t *buf = (uint8_t *)malloc((size_t)sz);
	if (!buf) { fclose(f); fail(err, errsz, "out of memory"); return NULL; }
	size_t rd = fread(buf, 1, (size_t)sz, f);
	fclose(f);
	if (rd != (size_t)sz) { free(buf); fail(err, errsz, "short read"); return NULL; }
	*out_len = (size_t)sz;
	return buf;
}

/* Extract the Trampoline payload FROM THE ROM the user already configured (#357).
 *
 * MacOS.elf was never conceptually a second user-supplied file: it is a parcel inside the
 * Mac OS ROM. Requiring it separately was an accident of bring-up, and an expensive one --
 * the staged default path lives under /tmp, and that copy being purged once cost a full day
 * of mis-diagnosis (2026-06-20).
 *
 * Measured first on the 9.0.1 ROM (2763530 B): the 94144-byte ELF is present VERBATIM at
 * offset 20480, and \x7fELF occurs EXACTLY ONCE in the whole file -- so no decompression or
 * parcel-format walk is needed, just a magic scan. #391 independently measured the admitted
 * v02.24 and v02.28 payloads. The OldWorld 1.1 ROM contains zero ELF magics.
 *
 * We scan rather than hardcode offset 20480 on purpose: the manifest check is what actually
 * establishes payload identity, and avoids coupling extraction to a container offset. Every
 * candidate is verified against the exact manifest row already bound from the complete decoded
 * SHA-256 and source-container MD5, so a wrong match is skipped rather than loaded.
 *
 * NOTE this reads the ROM *file*, not the in-memory image, so it is unaffected by whatever
 * decompression the ROM loader applies to a CHRP ROM.
 */
static bool tramp_asset_matches(const TrampRomIdentity *identity,
	                            const uint8_t *asset, size_t len)
{
	return tramp_asset_matches_rom_identity(identity, asset, len);
}

static uint8_t *extract_asset_from_rom(const TrampRomIdentity *identity,
	                                   const char **out_rom_path, size_t *out_len,
                                       char *err, size_t errsz)
{
	const char *rom_path = PrefsFindString("rom");
	*out_rom_path = rom_path;
	if (!rom_path || !rom_path[0]) { fail(err, errsz, "no `rom` preference set"); return NULL; }

	size_t rom_len = 0;
	uint8_t *rom = read_asset(rom_path, &rom_len, err, errsz);
	if (!rom) return NULL;
	if (identity == NULL || rom_len < identity->trampoline_size) {
		free(rom);
		fail(err, errsz, "ROM file is smaller than the Trampoline payload");
		return NULL;
	}

	static const uint8_t kElfMagic[4] = { 0x7f, 'E', 'L', 'F' };
	for (size_t i = 0; i + identity->trampoline_size <= rom_len; i++) {
		if (memcmp(rom + i, kElfMagic, sizeof kElfMagic) != 0)
			continue;
		if (tramp_fnv1a64(rom + i, identity->trampoline_size) !=
		    identity->trampoline_fnv1a64)
			continue;                       /* an ELF, but not OUR payload -- keep looking */
		uint8_t *asset = (uint8_t *)malloc(identity->trampoline_size);
		if (!asset) { free(rom); fail(err, errsz, "out of memory"); return NULL; }
		memcpy(asset, rom + i, identity->trampoline_size);
		free(rom);
		*out_len = identity->trampoline_size;
		fprintf(stderr, "[S2B-ASSET-FROM-ROM] extracted the %u-byte %s Trampoline payload from "
		        "the configured ROM at offset %zu (identity verified) - no staged MacOS.elf needed\n",
		        identity->trampoline_size, identity->family, i);
		return asset;
	}

	free(rom);
	fail(err, errsz, "no manifest-matching ELF payload found in the ROM");
	return NULL;
}

/* HARD FATAL on a missing/invalid staged asset. The HEAVY/NewWorld boot CANNOT
 * proceed without the real MacOS.elf — historically the caller swallowed the -1
 * and "stayed on the forge path", which silently degraded into a confusing
 * 0x20000000 crash (cost a full day of mis-diagnosis when /tmp purged the asset,
 * 2026-06-20). The asset is proprietary (extracted from the Mac OS ROM, NOT in the
 * repo). Extraction/staging guidance: docs/planning/newsheep/ASSETS-AND-TOOLING.md. */
static void tramp_asset_fatal(const char *path, const char *reason,
	                          const TrampRomIdentity *identity)
{
	fprintf(stderr,
	    "\n"
	    "================= FATAL: Trampoline asset missing or invalid =================\n"
	    "  %s\n"
	    "  Path tried : %s\n"
	    "  Need       : ROM-matched MacOS.elf (%s, %u bytes, FNV-1a-64 %016llx)\n"
	    "  Fix        : stage that file at the path above, or point %s at a valid copy.\n"
	    "  Note       : MacOS.elf is extracted from the Mac OS ROM (proprietary, not in\n"
	    "               the repo). How to extract/stage it: docs/planning/newsheep/\n"
	    "               ASSETS-AND-TOOLING.md\n"
	    "  STOPPING — refusing to limp into a degraded boot (was a silent 0x20000000).\n"
	    "==============================================================================\n",
	    reason, path, identity ? identity->family : "unsupported ROM",
	    identity ? identity->trampoline_size : 0,
	    (unsigned long long)(identity ? identity->trampoline_fnv1a64 : 0), TRAMP_ASSET_ENV);
	fflush(stderr);
	exit(1);
}

int TrampolineLoaderRun(void)
{
	char err[160] = {0};
	size_t len = 0;
	uint8_t *asset = NULL;
	const char *path = NULL;
	const char *explicit_path = getenv(TRAMP_ASSET_ENV);
	const uint32_t rom_cksum = ((uint32_t)ROMBaseHost[0] << 24) |
	                           ((uint32_t)ROMBaseHost[1] << 16) |
	                           ((uint32_t)ROMBaseHost[2] << 8) |
	                            (uint32_t)ROMBaseHost[3];
	const TrampRomIdentity *identity = g_active_rom_identity;
	if (identity != NULL && identity->rom_checksum != rom_cksum)
		identity = NULL;
	if (identity == NULL)
		tramp_asset_fatal("<configured ROM>",
		                  "[S2B-ROM-UNSUPPORTED] no admitted ROM/Trampoline pairing",
		                  identity);

	if (explicit_path && explicit_path[0]) {
		/* An EXPLICIT override is the only source considered, and its failure is fatal. We do
		 * NOT silently fall back to some other copy: if the operator named a file, a boot that
		 * quietly read different bytes would make every downstream measurement a lie. (Same
		 * rule the asset resolver in tools/sheeplib follows.) */
		path = explicit_path;
		asset = read_asset(path, &len, err, sizeof err);
		if (!asset)
			tramp_asset_fatal(path, "[S2B-ASSET-MISSING] cannot read the MacOS.elf named by "
			                        TRAMP_ASSET_ENV, identity);
	} else {
		/* Otherwise: a staged file if one is present (back-compat -- an existing setup keeps
		 * reading exactly the file it read before), else extract the parcel from the ROM. */
		path = TRAMP_ASSET_DEFAULT_PATH;
		asset = read_asset(path, &len, err, sizeof err);
		if (asset && !tramp_asset_matches(identity, asset, len)) {
			/* A staged file that fails identity is not a reason to die while the configured
			 * ROM may still hold the real thing -- say so and fall through. */
			fprintf(stderr, "[S2B-ASSET-STALE] staged '%s' does not match the active ROM manifest; "
			        "trying the configured ROM instead\n", path);
			free(asset);
			asset = NULL;
		}
		if (!asset) {
			const char *rom_path = NULL;
			asset = extract_asset_from_rom(identity, &rom_path, &len, err, sizeof err);
			if (asset)
				path = rom_path;            /* provenance: report what we actually loaded */
			else
				tramp_asset_fatal(rom_path && rom_path[0] ? rom_path : path,
				                  "[S2B-ASSET-MISSING] no staged MacOS.elf, and the configured "
				                  "ROM does not contain its manifest-matching Trampoline payload",
				                  identity);
		}
	}

	/* A-4 integrity: size + FNV-1a-64 must match the active ROM manifest. (Already verified for the
	 * ROM-extracted path -- re-checking is free and keeps one authoritative gate.) */
	if (!tramp_asset_matches(identity, asset, len)) {
		free(asset);
		tramp_asset_fatal(path,
		                  "[S2B-ASSET-MISMATCH] MacOS.elf identity does not match the admitted ROM",
		                  identity);
	}

	TrampImage img;
	if (tramp_parse_elf(asset, len, &img, err, sizeof err) < 0) {
		free(asset);
		tramp_asset_fatal(path, "[S2B-ASSET-MISMATCH] staged MacOS.elf failed ELF parse",
		                  identity);
	}
	if (img.entry != identity->trampoline_entry) {
		fprintf(stderr,
		        "[S2B-LOADER] ELF entry 0x%x disagrees with the exact %s manifest entry 0x%x - REFUSING\n",
		        img.entry, identity->family, identity->trampoline_entry);
		free(asset);
		return -1;
	}

	/* The placed image must fit below the top of guest RAM. */
	uint32_t aperture_top = RAMBase + RAMSize;
	uint32_t image_top = 0;
	for (int i = 0; i < img.n_seg; ++i) {
		const uint64_t end = (uint64_t)img.seg[i].vaddr + img.seg[i].memsz;
		if (end > image_top && end <= UINT32_MAX)
			image_top = (uint32_t)end;
	}
	if (image_top == 0 || image_top > RAMSize) {
		fprintf(stderr, "[S2B-LOADER] guest RAM (%u bytes) too small for the Trampoline "
		        "image top 0x%x - REFUSING\n", RAMSize, image_top);
		free(asset);
		return -1;
	}
	/* Placement is at absolute guest addresses (data 0x100000 / exec 0x200000),
	 * which live in low RAM. Aperture check uses RAMSize as the high bound. */
	if (tramp_place_image(asset, len, &img, tramp_mac2host, NULL, RAMSize, err, sizeof err) < 0) {
		fprintf(stderr, "[S2B-LOADER] placement refused: %s (Stop-rule #6 - no relocation)\n", err);
		free(asset);
		return -1;
	}
	(void)aperture_top;

	g_loader_exec_range_count = tramp_boot_executable_ranges(&img,
		identity->shim_entry, g_loader_exec_ranges, TRAMP_MAX_SEG + 1);
	g_loader_all_range_count = 0;
	for (int i = 0; i < img.n_seg && g_loader_all_range_count < TRAMP_MAX_SEG; ++i) {
		if (img.seg[i].memsz == 0)
			continue;
		g_loader_all_ranges[g_loader_all_range_count].base = img.seg[i].vaddr;
		g_loader_all_ranges[g_loader_all_range_count].size = img.seg[i].memsz;
		g_loader_all_range_count++;
	}
	free(asset);
	g_loader_ran = true;
	fprintf(stderr, "[S2B-LOADER] placed %d PT_LOAD from '%s' (family=%s entry=0x%x "
	        "image-top=0x%x, bytes=%zu)\n", img.n_seg, path, identity->family,
	        img.entry, image_top, len);
	return 0;
}

bool TrampolineLoaderRan(void)
{
	return g_loader_ran;
}

int TrampolineLoaderExecutableRanges(TrampExecutableRange *out, int capacity)
{
	if (!out || capacity <= 0)
		return 0;
	const int n = g_loader_exec_range_count < capacity ?
		g_loader_exec_range_count : capacity;
	for (int i = 0; i < n; ++i)
		out[i] = g_loader_exec_ranges[i];
	return n;
}

/* #1078: every placed PT_LOAD range (executable AND data/bss), family-agnostic
 * (the v02.21 family places the same two vaddrs with different filesz/memsz -
 * see trampoline_loader.h's TRAMP_ENTRY_V0221 comment - so a launch-time BAT
 * producer must size itself from THIS live-loaded geometry, never from the
 * TRAMP_DATA_MEMSZ/TRAMP_EXEC_FILESZ manifest constants, which are only the
 * default family's numbers). */
int TrampolineLoaderAllSegmentRanges(TrampExecutableRange *out, int capacity)
{
	if (!out || capacity <= 0)
		return 0;
	const int n = g_loader_all_range_count < capacity ?
		g_loader_all_range_count : capacity;
	for (int i = 0; i < n; ++i)
		out[i] = g_loader_all_ranges[i];
	return n;
}

/* ================================================================== *
 *  BootX pre-stage: stage the 4MB Mac OS ROM image into guest RAM.   *
 * ================================================================== */

static uint32_t g_rom_virt    = 0;
static uint32_t g_parcel_size = 0;

uint32_t TrampolineRomVirt(void)    { return g_rom_virt; }
uint32_t TrampolineParcelSize(void) { return g_parcel_size; }

/* Faithful-staging default: slice the COMPRESSED 'prcl' toolbox-parcels
 * container out of the user's NewWorld .rom file at boot.
 *
 * WHY: the real Trampoline's AAPL,toolbox-parcels reader UNCONDITIONALLY
 * decompresses the parcels image it is handed. SheepShaver decompresses the
 * .rom into its ROM aperture at 0x50000000; staging THOSE already-decompressed
 * bytes makes the Trampoline decompress them a SECOND time -> garbage into the
 * KernelCode gap (the 2026-06-15 faithful-staging finding). Slicing the
 * COMPRESSED container instead lets the real decompressor produce a correct
 * NanoKernel image, and the NK body runs.
 *
 * This mirrors SheepShaver/tools/extract-toolbox-parcels.py and rom_decode.hpp's
 * parcels-offset/parcels-size parse (no hardcoded 0x1bfc0/0x259c8c). The source
 * is the user's ALREADY-PRESENT ROM asset, read at boot — NEVER a committed
 * ROM-derived blob. Returns a malloc'd buffer (caller frees) + *out_len, or
 * NULL with *err set. */
static uint8_t *slice_compressed_prcl(size_t *out_len, char *err, size_t errsz)
{
	const char *rom_path = PrefsFindString("rom");
	if (!rom_path || !rom_path[0]) { fail(err, errsz, "no 'rom' pref set"); return NULL; }

	size_t file_len = 0;
	uint8_t *data = read_asset(rom_path, &file_len, err, errsz);
	if (!data) return NULL;

	if (file_len < 11 || memcmp(data, "<CHRP-BOOT>", 11) != 0) {
		free(data); fail(err, errsz, "ROM is not a <CHRP-BOOT> container"); return NULL;
	}

	uint32_t off = 0, siz = 0;
	int schema = ROM_PRCL_SCHEMA_PARCELS;
	if (!rom_parse_compressed_prcl_range(data, file_len, &off, &siz, &schema,
	                                     err, errsz)) {
		free(data);
		return NULL;
	}
	const bool expect_lzss = TrampolineToolboxUsesLzssProperty();
	if ((schema == ROM_PRCL_SCHEMA_LZSS) != expect_lzss) {
		free(data);
		fail(err, errsz, "compressed payload schema disagrees with exact ROM identity");
		return NULL;
	}

	uint8_t *blob = (uint8_t *)malloc(siz);
	if (!blob) { free(data); fail(err, errsz, "out of memory"); return NULL; }
	memcpy(blob, data + off, siz);
	free(data);
	*out_len = siz;
	fprintf(stderr, "[S2B-PARCEL] faithful default: sliced compressed 'prcl' container "
	        "(schema=%s offset=0x%x size=0x%x) from ROM '%s'\n",
	        schema == ROM_PRCL_SCHEMA_LZSS ? "lzss" : "parcels",
	        off, siz, rom_path);
	return blob;
}

/* #1151 caller-supplied staging base (see TrampolineSetPlannedRomVirt in the
 * header). 0 = unset. Consulted by BOTH TrampolineRomVirtPlanned() and
 * TrampolineStageParcels() so the planned and actual apertures can never
 * disagree — a disagreement would author a bank hole around the wrong region. */
static uint32_t g_rom_virt_planned_override = 0;

void TrampolineSetPlannedRomVirt(uint32_t rom_virt)
{
	if (rom_virt & (0x400000u - 1)) {
		fprintf(stderr, "[S2B-PARCEL] planned rom_virt override 0x%08x is not "
		        "4MB-aligned - IGNORED\n", rom_virt);
		return;
	}
	g_rom_virt_planned_override = rom_virt;
}

/* The one resolver both entry points use. Precedence: explicit NS_M18_ROM_VIRT >
 * caller override > compiled default. */
static uint32_t tramp_resolve_rom_virt(void)
{
	if (const char *e = getenv("NS_M18_ROM_VIRT"))
		return (uint32_t)strtoul(e, NULL, 0);
	if (g_rom_virt_planned_override != 0)
		return g_rom_virt_planned_override;
	return TRAMP_ROM_VIRT_DEFAULT;
}

uint32_t TrampolineRomVirtPlanned(void)
{
	uint32_t rom_virt = tramp_resolve_rom_virt();
	if (rom_virt & (0x400000u - 1))
		return 0;   /* staging would REFUSE this; report "no planned aperture" */
	return rom_virt;
}

int TrampolineStageParcels(void)
{
	/* rom_virt: 4MB-aligned guest-physical base (env-overridable). Kept in sync
	 * with TrampolineRomVirtPlanned() above — the #1151 bank carve reads that
	 * one because it runs before staging. */
	uint32_t rom_virt = tramp_resolve_rom_virt();
	if (rom_virt & (0x400000u - 1)) {
		fprintf(stderr, "[S2B-PARCEL] rom_virt 0x%08x is not 4MB-aligned - REFUSING\n", rom_virt);
		return -1;
	}

	/* Source selection (FAITHFUL-STAGING default — 2026-06-15 footgun fix).
	 *  - Default (no NS_M18_PARCEL_FILE): slice the COMPRESSED 'prcl' container
	 *    out of the user's ROM file at boot (slice_compressed_prcl) and stage
	 *    THAT, so the real Trampoline decompressor produces a correct NanoKernel
	 *    image. Staging the DECOMPRESSED aperture bytes (the old default) made
	 *    the Trampoline decompress them a SECOND time -> garbage KernelCode; that
	 *    silent footgun is now closed (FAIL LOUD [S2B-PARCEL-NOSRC] if the prcl
	 *    cannot be sliced — never stage decompressed garbage).
	 *  - Override: NS_M18_PARCEL_FILE (a path) takes precedence — stage that file
	 *    verbatim (e.g. a pre-extracted compressed 'prcl' container). */
	const char *parcel_file = getenv("NS_M18_PARCEL_FILE");
	uint8_t *src = NULL;
	size_t   src_len = 0;
	uint8_t *src_owned = NULL;

	if (parcel_file && parcel_file[0]) {
		char ferr[160] = {0};
		src_owned = read_asset(parcel_file, &src_len, ferr, sizeof ferr);
		if (!src_owned) {
			fprintf(stderr, "[S2B-PARCEL] NS_M18_PARCEL_FILE '%s' unreadable (%s) - REFUSING\n",
			        parcel_file, ferr);
			return -1;
		}
		src = src_owned;
	} else {
		char ferr[160] = {0};
		src_owned = slice_compressed_prcl(&src_len, ferr, sizeof ferr);
		if (!src_owned) {
			fprintf(stderr, "[S2B-PARCEL-NOSRC] cannot slice the compressed 'prcl' container "
			        "from the ROM (%s) and no NS_M18_PARCEL_FILE override set - REFUSING to "
			        "stage decompressed garbage (faithful-staging is the default)\n", ferr);
			return -1;
		}
		src = src_owned;
	}

	uint32_t size = (uint32_t)src_len;
	if (size > TRAMP_PARCEL_SIZE) {
		/* FAIL LOUD: silently truncating the staged container corrupts it — for the
		 * compressed 'prcl' the decompressor would then emit garbage KernelCode, the
		 * exact footgun faithful-staging closes. Refuse rather than cap. */
		fprintf(stderr, "[S2B-PARCEL-OVERSIZE] staged parcel container is 0x%08x bytes > "
		        "aperture 0x%08x - REFUSING to truncate (raise TRAMP_PARCEL_SIZE)\n",
		        (uint32_t)src_len, (uint32_t)TRAMP_PARCEL_SIZE);
		free(src_owned);
		return -1;
	}

	/* PHASE-0 runtime verification: the aperture must hold the DECOMPRESSED image
	 * (ConfigInfo ROMImageBaseOffset @ +0x30D028 == 0xFFCF3000). Verify against the
	 * aperture regardless of source (the aperture is always the decompressed ROM). */
	uint32_t cfg = ((uint32_t)ROMBaseHost[0x30D028] << 24) |
	               ((uint32_t)ROMBaseHost[0x30D029] << 16) |
	               ((uint32_t)ROMBaseHost[0x30D02A] << 8)  |
	                (uint32_t)ROMBaseHost[0x30D02B];
	fprintf(stderr, "[S2B-PARCEL] PHASE-0 ConfigInfo probe: aperture[0x5030D028]=0x%08x "
	        "(expect 0xFFCF3000 = decompressed image present)\n", cfg);
	if (cfg != 0xFFCF3000u)
		fprintf(stderr, "[S2B-PARCEL] WARNING: ConfigInfo mismatch - the ROM aperture may "
		        "not be the decompressed 9.0.1 image; NanoKernelEntry may be garbage\n");

	/* Bounds: [rom_virt, rom_virt+size) must fit below RAMSize and not overlap the
	 * loaded MacOS.elf / shim (tops ~0x211000). */
	uint64_t end = (uint64_t)rom_virt + size;
	if (end > RAMSize) {
		fprintf(stderr, "[S2B-PARCEL] rom_virt+size 0x%llx exceeds RAMSize 0x%x - REFUSING\n",
		        (unsigned long long)end, RAMSize);
		if (src_owned) free(src_owned);
		return -1;
	}
	if (rom_virt < 0x00220000u) {
		fprintf(stderr, "[S2B-PARCEL] rom_virt 0x%08x overlaps the loaded MacOS.elf/shim "
		        "region (<0x220000) - REFUSING\n", rom_virt);
		if (src_owned) free(src_owned);
		return -1;
	}

	uint8_t *dst = Mac2HostAddr(rom_virt);
	memcpy(dst, src, size);

	g_rom_virt    = rom_virt;
	g_parcel_size = size;
	if (src_owned) free(src_owned);

	/* Derive the NanoKernel launch geometry from the STAGED ConfigInfo rather
	 * than hardcoding it — the log must reflect what the Trampoline actually
	 * computes, not a constant (2026-06-15 watchpoint-grounded offset model):
	 *
	 *   ConfigInfo lives at image+0x30D000.
	 *   KernelCodeBase   = ConfigInfo[+0x38]   (image-relative, =0x300000 on 9.0.1)
	 *   KernelCodeOffset = ConfigInfo[+0x4C]   (=0x3000 on 9.0.1)
	 *
	 *   LAUNCH STUB  = rom_virt + KernelCodeBase + KernelCodeOffset   (=0xF03000)
	 *                  A legit BAT-clearing launch shim the NK package intends;
	 *                  the Trampoline jumps HERE first. It reads the continuation
	 *                  from its boot-args block ([r21+0x18]) and blr's to it.
	 *   NK BODY entry = rom_virt + ConfigInfoOff(0x30D000) + KernelCodeOffset (=0xF10000)
	 *                  This is the CONTINUATION the stub jumps to. Watchpoint-proven:
	 *                  the Trampoline writes exactly this into boot_args[+0x18].
	 *
	 * Both anchors share KernelCodeOffset but DIFFER in base (KernelCodeBase
	 * 0x300000 stub vs ConfigInfo 0x30D000 body) — the 0xD000 dual-anchor that
	 * earlier passes mis-read as an "entry-offset confusion". */
	auto cfg_be = [](uint32_t off) -> uint32_t {
		return ((uint32_t)ROMBaseHost[off] << 24) | ((uint32_t)ROMBaseHost[off+1] << 16) |
		       ((uint32_t)ROMBaseHost[off+2] << 8) | (uint32_t)ROMBaseHost[off+3];
	};
	uint32_t kcode_base = cfg_be(0x30D038);     /* ConfigInfo+0x38 */
	uint32_t kcode_off  = cfg_be(0x30D04C);     /* ConfigInfo+0x4C */
	uint32_t nk_stub    = rom_virt + kcode_base + kcode_off;
	uint32_t nk_entry   = rom_virt + 0x30D000u + kcode_off;
	fprintf(stderr, "[S2B-PARCEL] staged %u KB ROM image into guest [0x%08x,0x%08x) from %s; "
	        "%s=(0x%08x,0x%08x); KernelCodeBase=0x%x KernelCodeOffset=0x%x; "
	        "NK launch-stub=0x%08x -> NK body(continuation)=0x%08x\n",
	        size / 1024, rom_virt, rom_virt + size,
	        (parcel_file && parcel_file[0]) ? parcel_file : "compressed 'prcl' sliced from ROM",
	        TrampolineToolboxUsesLzssProperty() ? "AAPL,toolbox-image,lzss" :
	                                               "AAPL,toolbox-parcels",
	        rom_virt, size, kcode_base, kcode_off, nk_stub, nk_entry);
	return 0;
}

#endif /* TRAMPOLINE_LOADER_STANDALONE_TEST */
