/*
 *  trampoline_loader.h - NS_M18 Stage 2b, T1: staged-asset MacOS.elf ELF loader
 *
 *  Operation NewSheep. Loads the identity-verified, ROM-matched Trampoline
 *  (MacOS.elf) and places its 2 PT_LOAD segments at their fixed ELF vaddrs in
 *  guest RAM, behind NS_M18_TRAMPOLINE, MachineProfileIsNewWorld(), and the exact
 *  admitted-ROM manifest. NO relocation off vaddrs (ET_EXEC; the PIC entry stub
 *  self-relocates - Stop-rule #6). T1 ONLY loads; T3 sets registers + jumps.
 *
 *  Plan: docs/archive/2026-06/superpowers/plans/2026-06-15-ss-m18-s2b-impl-loader-launch.md (rev-2).
 *  Contracts: docs/archive/2026-06/newsheep/FINDINGS-s2b-loader-handoff.md.
 *
 *  The pure ELF-parse/place and exact-ROM identity core has no emulator
 *  dependency and is exercised standalone by test_trampoline_loader.cpp. The
 *  remaining emulator-facing wrapper is compiled only outside that build.
 */

#ifndef TRAMPOLINE_LOADER_H
#define TRAMPOLINE_LOADER_H

#include <stddef.h>
#include <stdint.h>

/* ------------------------------------------------------------------ *
 *  Asset manifest (A-4: pinned, reproducible; the loader FAILS LOUD   *
 *  if the staged asset is absent or its identity does not match).     *
 * ------------------------------------------------------------------ */

/* Backward-compatible defaults for the original staged v02.27 Trampoline. The
 * binary is not committed; normal boots now extract the ROM-matched payload.
 * NS_M18_ASSET remains an explicit override and must match the active manifest. */
#define TRAMP_ASSET_DEFAULT_PATH "/tmp/newsheep/dump-9.0.1/MacOS.elf"
/* The PERMANENT source the staged copy above is made from.
 *
 * Technical: TRAMP_ASSET_DEFAULT_PATH lives under /tmp, which macOS purges, so
 * the staged file is a cache, not durable state.
 * Plain: when /tmp was purged the only re-staging instruction lived in AGENTS.md
 * section 9 and docs/planning/newsheep/ASSETS-AND-TOOLING.md, so a fresh
 * worktree had to go doc-hunting from a bare "asset absent" failure. Naming the
 * source at the point of failure turns that into one cp. The file itself is
 * proprietary and never committed; only this path is. */
#define TRAMP_ASSET_PERMANENT_SOURCE \
	"/Users/Shared/macemu/newworld-roms/2001-12-19 - Mac OS ROM 9.0.1.rom.src/MacOS.elf"
#define TRAMP_ASSET_ENV          "NS_M18_ASSET"
#define TRAMP_ASSET_SIZE         94144u
#define TRAMP_ASSET_MD5          "1300a95e1a243c582c6c7d619075075a"
#define TRAMP_ASSET_FNV1A64      0xd48d6ab1eca34849ULL  /* FNV-1a-64 of the 94144 B asset */

/* #391 graduated admission manifest.  These are exact measured decoded-ROM,
 * source-container, and ELF pairings, not a range check and not a lenient
 * family predicate. PatchROM() hashes the complete source bytes before mutation
 * and binds the selected table row for the loader, so a shared 32-bit header
 * word cannot select a schema or a differently admitted Trampoline. */
#define TRAMP_ROM_CHECKSUM_V0213 0xb8d0b672u
#define TRAMP_ROM_CHECKSUM_V0221 0xe20aa0d0u
#define TRAMP_ROM_CHECKSUM_V0224 0xed26a1efu
#define TRAMP_ROM_CHECKSUM_V0227 0xec86128eu
#define TRAMP_ROM_CHECKSUM_V0227_881 0xec96aeb6u
#define TRAMP_ROM_CHECKSUM_V0228 0xecc6f29au
#define TRAMP_ROM_CHECKSUM_V0228_1021 0xecb73ad5u
#define TRAMP_ROM_DECODED_SHA256_V0213 "6aaa3be0f4783c70b2690e6621e54d4eef5e0068598bd27e32f1c466dca2fcbb"
#define TRAMP_ROM_DECODED_SHA256_V0221 "30015cda600dcb387ff6a87a226885dafc3b2f22ee90e8958443c115a3b76cf7"
#define TRAMP_ROM_DECODED_SHA256_V0224 "8f38dceae5a81e307995ef33f9cfa435661eac5b13b6c9b5797a5d9f75880496"
#define TRAMP_ROM_DECODED_SHA256_V0227 "0bc7a4a443a4780c4e9f13561301d881770e036684a8bb55dfdc1cd7546d59d8"
#define TRAMP_ROM_DECODED_SHA256_V0227_881 "5a4a92ebc0d2fb65a9ff450f9a3e13fb7c6162eadf5fc873c85c83ad4d0227ee"
#define TRAMP_ROM_DECODED_SHA256_V0228 "7d40a03654aadaec731e98ae797b219f613284cb54ac7722b6c03aaa3f9f6fb7"
#define TRAMP_ROM_DECODED_SHA256_V0228_1021 "ec75f96093f4643b354879ac59ae75ab8b4e6956d1f6306e310932f49e1f0305"
#define TRAMP_ROM_CONTAINER_MD5_V0213 "97fae52ee255e1dc98d50ed77042804c"
#define TRAMP_ROM_CONTAINER_MD5_V0221 "5e9a959067e1261d19427f983dd10162"
#define TRAMP_ROM_CONTAINER_MD5_V0224 "f97d43821fea307578697a64b1705f8b"
#define TRAMP_ROM_CONTAINER_MD5_V0227 "66210b4f71df8a580eb175f52b9d0f88"
#define TRAMP_ROM_CONTAINER_MD5_V0227_881 "fed4f785146d859d3c1b7fca42c07d9a"
#define TRAMP_ROM_CONTAINER_MD5_V0228 "d69b40cf8fe0fa00c98c75dd41e888d4"
#define TRAMP_ROM_CONTAINER_MD5_V0228_1021 "9dfbd3d5e43706ae44dfde03dd4ad6a0"
#define TRAMP_ASSET_SIZE_V0213   74552u
#define TRAMP_ASSET_SIZE_V0221   81112u
#define TRAMP_ASSET_SIZE_V0224   94144u
#define TRAMP_ASSET_SIZE_V0227   94144u
#define TRAMP_ASSET_SIZE_V0228   94216u
#define TRAMP_ASSET_FNV1A64_V0213 0xa1cdc1298d48e1c8ULL
#define TRAMP_ASSET_FNV1A64_V0221 0xb0b53807f71b1233ULL
#define TRAMP_ASSET_FNV1A64_V0224 0xd48d6ab1eca34849ULL
#define TRAMP_ASSET_FNV1A64_V0227 0xd48d6ab1eca34849ULL
#define TRAMP_ASSET_FNV1A64_V0228 0x050d80953a957ecdULL
// Complete postimages regenerated with the appended runtime-mount EmulOp.
// The extra high-ROM dispatcher row changes every admitted family mirror.
#define TRAMP_MIRROR_FNV1A64_V0213 0x4ace6d87a951219cULL
#define TRAMP_MIRROR_FNV1A64_V0221 0x80b4cd2a3e99cd6bULL
#define TRAMP_MIRROR_FNV1A64_V0224 0xef8d9b32a3076ca3ULL
#define TRAMP_MIRROR_FNV1A64_V0227 0xea616d535c4d767dULL
#define TRAMP_MIRROR_FNV1A64_V0227_EXPERIMENTAL_128M 0xed65e7e1fe61c737ULL
#define TRAMP_MIRROR_FNV1A64_V0227_881 0x190e275b5b9b620eULL
#define TRAMP_MIRROR_FNV1A64_V0228 0x1c021a571a2b32a9ULL
// Exact source/closed-plan derivation for the 512 MiB Coherent aperture profile.
#define TRAMP_MIRROR_FNV1A64_V0228_COHERENT_512M 0xbc5ee7460a3b0a58ULL
// Exact closed-plan postimages for MacOS9Lives 10.2.1 (NanoKernel v02.28).
#define TRAMP_MIRROR_FNV1A64_V0228_1021 0xf8198f813de3d4ccULL
#define TRAMP_MIRROR_FNV1A64_V0228_1021_COHERENT_512M 0x86ac395b257c4eadULL

/* NanoKernel v02.21 (the Mac OS ROM shipped with Mac OS 9.1) uses the measured
 * launch geometry below. Its exact decoded/container/ELF identities and the
 * post-plan mirror hash are bound in the same closed manifest as every other
 * admitted family; no version range or operator override selects this row.
 *
 *   entry 0x0020cf6c   initial r1 0x00105e08   launch r2 TRAMP_LAUNCH_R2
 *   shim  0x0020e000   (page after the highest PT_LOAD end 0x0020dfd8)
 *   exec  PT_LOAD off 0x000100 vaddr 0x00200000 filesz/memsz 0x0000dfd8
 *   data  PT_LOAD off 0x00e100 vaddr 0x00100000 filesz 0x00005bd8 memsz 0x00017200
 */
#define TRAMP_ENTRY_V0221        0x0020cf6cu
#define TRAMP_SHIM_ENTRY_V0221   0x0020e000u
#define TRAMP_INITIAL_R1_V0221   0x00105e08u

typedef struct {
	uint32_t rom_checksum; /* decoded header word; retained as a family label only */
	const char *family;
	const char *rom_decoded_sha256;
	const char *rom_file_md5;
	uint32_t trampoline_size;
	uint64_t trampoline_fnv1a64;
	uint64_t post_plan_mirror_fnv1a64;
	/* Zero means this identity has no admitted alternate 128 MiB PMDT image. */
	uint64_t experimental_128m_pmdt_mirror_fnv1a64;
	uint32_t trampoline_entry;
	uint32_t launch_r2;
	uint32_t shim_entry;
	bool toolbox_uses_lzss_property;
} TrampRomIdentity;

static inline uint64_t tramp_rom_identity_post_plan_mirror_fnv1a64(
	const TrampRomIdentity *identity, bool experimental_128m_pmdt,
	bool coherent_512m = false)
{
	if (identity == NULL)
		return 0;
	if (coherent_512m) {
		if (experimental_128m_pmdt)
			return 0;
		if (identity->rom_checksum == TRAMP_ROM_CHECKSUM_V0228)
			return TRAMP_MIRROR_FNV1A64_V0228_COHERENT_512M;
		if (identity->rom_checksum == TRAMP_ROM_CHECKSUM_V0228_1021)
			return TRAMP_MIRROR_FNV1A64_V0228_1021_COHERENT_512M;
		return 0;
	}
	return experimental_128m_pmdt ?
		identity->experimental_128m_pmdt_mirror_fnv1a64 :
		identity->post_plan_mirror_fnv1a64;
}

/* Hash the complete decoded image and source container, then perform one exact
 * manifest lookup. NULL means unsupported. Header-only lookup is deliberately
 * not part of the production API. */
const TrampRomIdentity *tramp_rom_identity_lookup_exact(
	const uint8_t *decoded_rom, size_t decoded_size,
	const uint8_t *rom_container, size_t container_size);

#ifdef TRAMPOLINE_LOADER_STANDALONE_TEST
/* Manifest inspection only; excluded from the emulator so production callers
 * cannot accidentally regress to header-only admission. */
const TrampRomIdentity *tramp_rom_identity_for_test(uint32_t rom_checksum);
#endif

/* Exact byte-level pairing check used by the production loader and standalone
 * adversarial controls. Unknown ROMs and cross-family payloads return false. */
bool tramp_asset_matches_rom_identity(const TrampRomIdentity *identity,
	                                  const uint8_t *asset, size_t len);

/* ELF facts (re-verified from the asset; see plan "Codebase facts"). */
#define TRAMP_ENTRY              0x20f078u   /* PIC mflr/bl .+8 self-reloc stub */
#define TRAMP_DATA_VADDR         0x100000u   /* PT_LOAD rw: filesz 0x6bc0 memsz 0x19920 */
#define TRAMP_DATA_FILESZ        0x6bc0u
#define TRAMP_DATA_MEMSZ         0x19920u
#define TRAMP_EXEC_VADDR         0x200000u   /* PT_LOAD r-x: filesz 0x10260 memsz 0x10260 */
#define TRAMP_EXEC_FILESZ        0x10260u
#define TRAMP_APERTURE_TOP       0x210260u   /* highest placed guest addr (exec vaddr + memsz) */

/* ------------------------------------------------------------------ *
 *  CHRP launch ABI (T3 — the launch seam). Pinned from                *
 *  FINDINGS-s2b-loader-handoff.md Q-S2b.2 (r5/r2/entry SETTLED).       *
 * ------------------------------------------------------------------ */

/* r2 at CHRP entry = the Trampoline's TOC/SDA base (`[r2-0x60]` is read by the
 * PIC stub; r2=0x1001e8 pinned, NOT guessed). Entry is TRAMP_ENTRY (0x20f078). */
#define TRAMP_LAUNCH_R2          0x1001e8u

/* The r5 marshalling shim's loader-owned guest entry address (T2's
 * ns_ofci_shim_opcode() is written here by the T3 seam; this value becomes r5).
 * Chosen as the first page-aligned page ABOVE the staged-ELF footprint
 * (data 0x100000-0x119920, exec 0x200000-0x210260=TRAMP_APERTURE_TOP), with a
 * gap below the next page boundary: 0x210260 rounds up to page 0x211000. It is
 * therefore DISJOINT from both PT_LOAD ranges, inside the low guest-RAM aperture
 * the loader already writes (T1 places up to 0x210260 via Mac2HostAddr), and far
 * below the high kernel memory the Trampoline claims via /mmu (~0x68xxxxxx). The
 * shim needs only this single guest word (the EXEC_NATIVE intercept opcode); its
 * marshalling scratch is host-side (host of_cell[]), so no guest scratch buffer
 * is reserved. T4's /mmu recording stub asserts-fail ([S2B-SHIM-COLLIDE],
 * Stop-rule #13) if the Trampoline ever claims/maps this range — converting a
 * silent post-S1 collision into a logged tripwire. "Expected-free" is a static
 * argument (above the ELF top, below the kernel claim arena); a first-boot
 * memory-map probe to CONFIRM it is unclaimed is the named residue (Self-review
 * #1 / T-3). */
#define TRAMP_SHIM_ENTRY         0x211000u

/* Backward-compatible names for the original v02.27 control. */
#define TRAMP_ROM_CHECKSUM_9_0_1 TRAMP_ROM_CHECKSUM_V0227
#define TRAMP_ROM_FILE_MD5_9_0_1 TRAMP_ROM_CONTAINER_MD5_V0227
#define TRAMP_ROM_IMAGE_MD5_9_0_1 "7b1378be15d99ac1a15ab2fc22bcc56f"

/* ------------------------------------------------------------------ *
 *  Pure ELF parse + place core (no emulator dependency; unit-tested). *
 * ------------------------------------------------------------------ */

#define TRAMP_MAX_SEG 8

typedef struct {
	uint32_t vaddr;
	uint32_t off;     /* file offset of the segment bytes */
	uint32_t filesz;
	uint32_t memsz;
	uint32_t flags;   /* PF_X=1 PF_W=2 PF_R=4 */
} TrampSeg;

typedef struct {
	uint32_t entry;
	int      n_seg;   /* number of PT_LOAD segments collected */
	TrampSeg seg[TRAMP_MAX_SEG];
} TrampImage;

typedef struct {
	uint32_t base;
	uint32_t size;
} TrampExecutableRange;

/* #1078: compute a real-mode-identity PPC BAT pair (BEPI==BRPN, WIMG=0, PP=2,
 * Vs=Vp=1) covering [base, base+size) exactly, sized to the smallest valid
 * architectural BAT block (128 KiB-256 MiB, powers of 2) whose block-aligned
 * base still contains the whole range. Returns false (never coerces/truncates)
 * if size is 0, the range wraps past 4 GiB, or no valid block size covers it
 * (>256 MiB). See trampoline_loader.cpp for the full rationale + BAT encoding
 * cross-reference (paged_mmu.cpp / paged_mmu_live.cpp). Pure logic, no
 * emulator dependency - available in the standalone test build. */
bool tramp_identity_bat_for_range(uint32_t base, uint32_t size,
                                   uint32_t *out_batu, uint32_t *out_batl);

/* #1078 fix (architecture-review finding #1/#2): a plan for publishing
 * identity BATs across MULTIPLE placed ranges, all-or-nothing. Sizing each
 * range independently via tramp_identity_bat_for_range() rounds it up to a
 * power-of-2, block-aligned BAT block; that rounding can make two ranges'
 * ROUNDED blocks overlap even when the raw ranges themselves are disjoint
 * (e.g. two nearby small segments each rounded up to a large block). PPC BAT
 * overlap is undefined behavior on real hardware, so this function refuses
 * (returns false, message in err) rather than publish anything if:
 *   - there are more ranges than max_pairs (no silent first-N truncation);
 *   - any range fails to size (tramp_identity_bat_for_range() returns false);
 *   - any two ROUNDED blocks overlap in the effective address space (an
 *     identity BAT's BRPN equals its BEPI, so the effective-space check also
 *     covers the physical side - there is no second address space to check).
 * On success, out_plan holds exactly n_ranges BAT pairs, one per input range
 * in order, ready to publish. Pure logic, no emulator dependency. */
#define TRAMP_IDENTITY_BAT_MAX_PLAN 8
typedef struct {
	uint32_t batu[TRAMP_IDENTITY_BAT_MAX_PLAN];
	uint32_t batl[TRAMP_IDENTITY_BAT_MAX_PLAN];
	int n_blocks;
} TrampIdentityBatPlan;

bool tramp_identity_bat_plan_for_ranges(const TrampExecutableRange *ranges,
                                         int n_ranges, int max_pairs,
                                         TrampIdentityBatPlan *out_plan,
                                         char *err, size_t errsz);

/* Enumerate executable PT_LOAD ranges and the loader-owned OF callback shim.
 * They remain boot-owned for the emulator lifetime, so they retain
 * interpreter/decode-cache semantics even when physical RAM begins at zero. */
int tramp_boot_executable_ranges(const TrampImage *img, uint32_t shim_entry,
	TrampExecutableRange *out, int capacity);

/* Translate a guest address to a host pointer (emulator: Mac2HostAddr;
 * unit test: a flat mock-RAM base). */
typedef uint8_t *(*tramp_xlate_fn)(uint32_t guest_addr, void *ctx);

/* Parse the ELF header + program headers; collect PT_LOAD into out.
 * Validates: ELF magic, ELFCLASS32, ELFDATA2MSB (big-endian), EM_PPC, ET_EXEC.
 * Returns 0 on success, <0 on malformed input (message in err). */
int tramp_parse_elf(const uint8_t *elf, size_t size, TrampImage *out,
                    char *err, size_t errsz);

/* Place each PT_LOAD: copy filesz bytes to xlate(vaddr); zero-fill memsz-filesz.
 * Asserts every placed range stays below aperture_top and refuses (returns <0,
 * message in err) on overflow - NEVER a relocation hack (Stop-rule #6). The
 * caller is responsible for guest aperture base/bounds; this routine writes only
 * through xlate(). Returns 0 on success. */
int tramp_place_image(const uint8_t *elf, size_t size, const TrampImage *img,
                      tramp_xlate_fn xlate, void *ctx, uint32_t aperture_top,
                      char *err, size_t errsz);

/* FNV-1a-64 over a byte range (asset integrity check; matches TRAMP_ASSET_FNV1A64). */
uint64_t tramp_fnv1a64(const uint8_t *p, size_t n);

/* Hash and bind the exact unmodified decoded/container source pair before
 * PatchROM() can mutate or publish it. Returns NULL and clears the active row
 * for every unknown or incomplete identity. */
const TrampRomIdentity *TrampolineLoaderBindRomIdentity(
	const uint8_t *decoded_rom, size_t decoded_size,
	const uint8_t *rom_container, size_t container_size);

/* True only when the active row was returned by the complete decoded-SHA-256 /
 * container-MD5 lookup above and is the manifest's canonical v02.27 object.
 * Comparing the private row identity, rather than public header/family fields,
 * prevents a copied TrampRomIdentity or the shared header word from becoming
 * runtime admission authority. */
bool TrampolineLoaderActiveRomIsExactV0227(void);

/* Same contract for the manifest's canonical v02.24 object -- the family the
 * Mac OS 9.2.1 boot medium's ROM actually carries.  Consumers that need to key
 * behaviour on a NanoKernel family must go through this (or the sealed
 * RomCompatIsV0224() built on it), never through the family string. */
bool TrampolineLoaderActiveRomIsExactV0224(void);
/* Same complete-image, canonical private-row contract for supported v02.28. */
bool TrampolineLoaderActiveRomIsExactV0228(void);
// #3256: true once the ROM identity has been bound (exact match or not).
bool TrampolineLoaderRomIdentityBound(void);

uint32_t TrampolineLoaderShimEntry(void);

// Configuration admission is not proof that the loader's later I/O succeeded.
// Nondefault guest-owned RAM maps and mandatory-stop captures have no forge or
// legacy-alias fallback: every preparation owner must succeed before execution.
// Ordinary 256 MiB retains its historical fallback policy.
static inline const char *TrampolineRequiredPreparationFailure(bool required,
    bool loader_placed, bool parcels_staged, bool toolbox_published)
{
    if (!required) return 0;
    if (!loader_placed) return "real Trampoline placement failed";
    if (!parcels_staged) return "ROM parcel staging failed";
    if (!toolbox_published) return "toolbox property publication failed";
    return 0;
}

#ifndef TRAMPOLINE_LOADER_STANDALONE_TEST
/* ------------------------------------------------------------------ *
 *  Emulator-facing wrapper (boot-latched gate; reads the staged asset *
 *  and places it via Mac2HostAddr). Linked into the SheepShaver binary.*
 * ------------------------------------------------------------------ */

uint32_t TrampolineLoaderEntry(void);
uint32_t TrampolineLoaderLaunchR2(void);

bool TrampolineToolboxUsesLzssProperty(void);

/* Boot-latched gate: NS_M18_TRAMPOLINE + MachineProfileIsNewWorld() + one exact
 * admitted ROM/Trampoline pairing. Resolved ONCE (mirrors NkSupervisorEnabled()).
 * An unknown ROM emits [S2B-ROM-UNSUPPORTED] and returns false; PatchROM()
 * independently refuses it before guest launch when this frontier is enabled. */
bool TrampolineLoaderGateEnabled(void);

/* Load the staged asset and place its PT_LOAD segments into guest RAM. Must be
 * called only when TrampolineLoaderGateEnabled(). Returns 0 on success (and
 * latches TrampolineLoaderRan()), <0 on failure (asset missing/mismatched or
 * placement overlap - the loader STOPs, it does not partially place). T1 ONLY
 * loads; it does NOT set registers or jump (that is T3). */
int TrampolineLoaderRun(void);

/* True once TrampolineLoaderRun() has succeeded (for T5's two-gate forge
 * predicate: if (!TrampolineLoaderRan()) { ...forge... }). */
bool TrampolineLoaderRan(void);


int TrampolineLoaderExecutableRanges(TrampExecutableRange *out, int capacity);

/* Every placed PT_LOAD range (executable AND data/bss), family-agnostic -
 * unlike TrampolineLoaderExecutableRanges() this includes the writable
 * data/TOC segment (PF_X not set), which a launch-time identity-BAT producer
 * needs too (the CHRP entry's own PIC prologue reads its TOC/SDA pointer
 * table from there before doing anything else - #1078). */
int TrampolineLoaderAllSegmentRanges(TrampExecutableRange *out, int capacity);

/* ------------------------------------------------------------------ *
 *  BootX pre-stage (Operation NewSheep) — stage the 4MB Mac OS ROM    *
 *  parcel image into guest RAM so the Trampoline's BootScript can read *
 *  ConfigInfo (at image+0x30D000) and derive the real NanoKernelEntry  *
 *  (= rom_virt+0x310000). Models the CHRP <BOOT-SCRIPT>'s claim+copy.  *
 * ------------------------------------------------------------------ */

/* Default 4MB-aligned guest-physical base for the staged ROM image. Sits above
 * the loaded MacOS.elf (tops ~0x211000) and below the OF-CI claim arena floor
 * (0x01000000), so neither the loader nor the claim bump-allocator collide with
 * it. Override with NS_M18_ROM_VIRT (hex, must be 4MB-aligned). */
#define TRAMP_ROM_VIRT_DEFAULT  0x00C00000u
#define TRAMP_PARCEL_SIZE       0x00400000u   /* 4 MB toolbox ROM image */

/* Copy the 4MB Mac OS ROM image into guest RAM at rom_virt. Source (PHASE-0
 * verdict — see trampoline_loader.cpp): the DECOMPRESSED image already resident
 * in SheepShaver's ROM aperture at guest 0x50000000 (ROMBaseHost), which carries
 * ConfigInfo at +0x30D000. NS_M18_PARCEL_FILE (a path) overrides the source with
 * a staged file (e.g. the compressed 'prcl' Parcels container) for the
 * decompress-path fallback. Latches TrampolineRomVirt()/TrampolineParcelSize().
 * Returns 0 on success, <0 on failure (logged; caller stays on the launch path
 * but the Trampoline will read a garbage NanoKernelEntry). */
int TrampolineStageParcels(void);

/* The staged ROM image base / size (0 until TrampolineStageParcels() succeeds). */
/* The rom_virt the NEXT TrampolineStageParcels() will use, computable BEFORE
 * staging has run (TrampolineRomVirt() latches only afterwards). #1151: the
 * NW-TRAMP bank table is authored before the parcels are staged, so the bank
 * carve needs the planned aperture, not the latched one. Returns 0 if
 * NS_M18_ROM_VIRT is set to a non-4MB-aligned value (staging would refuse). */
uint32_t TrampolineRomVirtPlanned(void);

/* #1151 (docs/newworld-boot/I1151-PARK-MEDIUM-CONTROL.md §3, §7): let the caller
 * that owns the guest RAM geometry choose the staging base of the parcels
 * container.  Its one caller is NS_M18_NK_IMAGE_TOP in sheepshaver_glue.cpp.
 * ⛔ #1882 correction (ledger 1151-WILD-BLR, ROOT paragraph withdrawn;
 * 1151-NK-IMAGE-RELOCATABLE): this was added "so the image can be placed INSIDE
 * the region the NKSystemInfo bank table withholds from the blue world".  That
 * table is our forge record, which the live NanoKernel does not read, and moving
 * the staged container does not move the live NK (it stayed at 0x00f10000 when
 * the container moved 240 MB).  The setter only chooses where the container is
 * staged; it protects nothing from blue stores.
 * WHY a setter and not a computation here: this file is the portable machine-layer
 * loader and must not depend on RAMBase/RAMSize; the bank table is authored in
 * sheepshaver_glue.cpp BEFORE staging runs, which is exactly where the usable
 * extent is known. An explicit NS_M18_ROM_VIRT still WINS over this setter (an
 * operator override must not be silently overridden by a gate). Value must be
 * 4MB-aligned; 0 clears the override. */
void TrampolineSetPlannedRomVirt(uint32_t rom_virt);

uint32_t TrampolineRomVirt(void);
uint32_t TrampolineParcelSize(void);
#endif /* TRAMPOLINE_LOADER_STANDALONE_TEST */

#endif /* TRAMPOLINE_LOADER_H */
