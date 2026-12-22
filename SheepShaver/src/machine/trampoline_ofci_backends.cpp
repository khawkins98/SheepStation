/*
 *  trampoline_ofci_backends.cpp - NS_M18 Stage 2b, T4: the pinned OF-CI
 *  call-method backends. See include/trampoline_ofci_backends.h for the contract
 *  + the backend ownership map.
 *
 *  PURE (no emulator/kpx_cpu dependency): the of_call_method_fn backends log +
 *  return identity/plausible/benign results and the /mmu stub trips
 *  [S2B-SHIM-COLLIDE] on a reserved-shim-page overlap. Compiled into the binary
 *  AND exercised standalone by test_trampoline_ofci_wiring.cpp.
 *
 *  of_ci_callback's call-method path hands us (opaque, method, ihandle, in/n_in,
 *  out/n_out); it OVERWRITES out[0] with our return (the OF catch-result) AFTER we
 *  return, so method return VALUES go in out[1..] (out[0] is the catch slot).
 */

#include "trampoline_ofci_backends.h"
#include "trampoline_loader.h"   /* TRAMP_SHIM_ENTRY (macro only - no link dep) */
#include "paged_mmu_live.h"      /* /mmu=S1 first slice: pml shadow-verify + OF map ingest */
#include "machine_profile.h"
#include "ns_diagnostics_gate.h"

#include <stdio.h>
#include <stdlib.h>              /* getenv (NS_M18_MMU_S1 sub-gate) */
#include <string.h>

/* /mmu=S1 first-slice sub-gate. Default-OFF; ON adds ONLY a pml_route() shadow call + a
 * [S2B-MMU-S1] log beside the stub's own answer (the stub's out[] writes are UNCHANGED, so
 * gate-OFF is byte-identical and gate-ON is non-behavioral). Read directly (cached) with
 * MachineEnvFlag semantics — non-null, non-empty, not "0" — to keep this TU PURE (no
 * machine_profile link dep; the standalone wiring test never sets it). */
static int mmu_s1_shadow_on(void)
{
#if NS_ENABLE_DIAGNOSTICS
	static int cached = -1;
	if (cached < 0) {
		const char *e = getenv("NS_M18_MMU_S1");
		cached = (e && *e && strcmp(e, "0") != 0) ? 1 : 0;
	}
	return cached;
#else
	return 0;
#endif
}

/* The shim's reserved guest page [TRAMP_SHIM_ENTRY, +0x1000): the T3 launch seam
 * writes the EXEC_NATIVE intercept opcode here (= r5). If the Trampoline ever
 * claims/maps a range overlapping it, the recording stub trips the tripwire. */
static tramp_ofci_stop_fn g_stop_fn   = NULL;
static int                g_collisions = 0;
static uint32_t           g_shim_entry = TRAMP_SHIM_ENTRY;

/* ---- /mmu MINIMALLY-REAL backend state (NS_M18 S1-bringup) -----------------
 * The guest-physical apertures the V=P identity translate/map honor, published
 * by the gated launch seam (tramp_ofci_set_mmu_extent). Until set, all extents
 * are zero -> the standalone unit test keeps the historical identity behaviour
 * for in-aperture==[low guest RAM] and falls through to NOT-MAPPED logging for
 * the rest (it never sets extents, so its assertions on the recorded calls are
 * unchanged in the success path).
 *
 * NON-ACCEPTANCE: V=P is a BRINGUP approximation. It is correct only while the
 * NK's intended map is identity; a non-identity SR/BAT install must route to
 * S1's paged_mmu_translate. See the S1 Task-0 plan. */
static uint32_t g_ram_base = 0, g_ram_size = 0;   /* NATMEM/DT RAM window      */
static uint32_t g_rom_base = 0, g_rom_size = 0;   /* ROM aperture              */
static int      g_translate_calls = 0;
static int      g_map_calls       = 0;

/* Recorded /mmu map table. `map` RECORDS each (virt,phys,size,mode) request so a
 * later `translate` of a mapped virtual range returns the RECORDED phys (honoring
 * a non-identity phys!=virt map) rather than blind V=P identity. This is the point
 * where V=P ends — the first real divergence the Trampoline establishes via map
 * (e.g. mapping a low virtual window onto an MMIO physical aperture). Lookup order
 * in translate: recorded mappings FIRST, then V=P identity for the RAM/ROM
 * apertures, then NOT-MAPPED. Still NON-ACCEPTANCE: this records OF-level /mmu map
 * fidelity; it is NOT the live-NK SR/BAT translation window (owed to S1). */
#define MMU_MAP_MAX 32
static struct { uint32_t virt, phys, size, mode; } g_maps[MMU_MAP_MAX];
static int g_map_count = 0;

/* A sane cacheable, read/write WIMG+PP mode default for V=P RAM/ROM at this
 * early stage (WIMG=0b0010 M=coherent, PP=0b10 RW). Bringup placeholder — the
 * real per-EA mode comes from the NK's PTE/BAT once S1's live MMU is wired. */
#define MMU_MODE_CACHEABLE_RW  0x12u

void tramp_ofci_set_stop_fn(tramp_ofci_stop_fn fn) { g_stop_fn = fn; }
int  tramp_ofci_collision_count(void)              { return g_collisions; }
void tramp_ofci_set_shim_entry(uint32_t shim_entry) { g_shim_entry = shim_entry; }

void tramp_ofci_set_mmu_extent(uint32_t ram_base, uint32_t ram_size,
                               uint32_t rom_base, uint32_t rom_size)
{
	g_ram_base = ram_base; g_ram_size = ram_size;
	g_rom_base = rom_base; g_rom_size = rom_size;
	g_map_count = 0;                       /* fresh launch -> drop recorded maps */
}

/* If `virt` falls in a recorded map range, return 1 and write the recorded phys
 * (offset-preserving) + mode through the out params. Most-recent record wins on
 * overlap (the Trampoline re-maps a range only to change it). */
static int mmu_lookup_recorded(uint32_t virt, uint32_t *out_phys, uint32_t *out_mode)
{
	for (int i = g_map_count - 1; i >= 0; i--) {
		uint32_t b = g_maps[i].virt, e = b + g_maps[i].size;
		if (e < b) e = 0xffffffffu;                 /* size wrap -> clamp */
		if (virt >= b && virt < e) {
			if (out_phys) *out_phys = g_maps[i].phys + (virt - b);
			if (out_mode) *out_mode = g_maps[i].mode;
			return 1;
		}
	}
	return 0;
}

int tramp_ofci_mmu_translate_count(void) { return g_translate_calls; }
int tramp_ofci_mmu_map_count(void)       { return g_map_calls; }

/* Is `virt` inside a V=P identity aperture? At this pre-NK-install stage the
 * Trampoline addresses (a) low guest-physical [0, RAMSize) where the loaded
 * MacOS.elf image (~0x200000), BSS, and the claim arena (0x01000000..) live,
 * (b) the DT-declared RAM window [RAMBase, RAMBase+RAMSize), and (c) the ROM
 * aperture. All three are identity-mapped (phys==virt) before the NK programs
 * its own segments. Returns 1 if identity-valid. */
static int mmu_addr_is_identity(uint32_t virt)
{
	if (g_ram_size && virt < g_ram_size)                       return 1; /* low GPA */
	if (g_ram_size && virt >= g_ram_base &&
	    virt < g_ram_base + g_ram_size)                        return 1; /* RAM win */
	if (g_rom_size && virt >= g_rom_base &&
	    virt < g_rom_base + g_rom_size)                        return 1; /* ROM     */
	return 0;
}

/* Does the half-open guest range [base, base+size) overlap the reserved shim
 * page? size==0 is treated as a single byte (a point claim still trips). */
static int range_hits_shim(uint32_t base, uint32_t size)
{
	if (size == 0) size = 1;
	uint32_t end = base + size;
	if (end < base) end = 0xffffffffu;          /* wrap: clamp to top of memory */
	return (base < g_shim_entry + 0x1000u) && (end > g_shim_entry);
}

static int shim_collide(const char *method, uint32_t base, uint32_t size)
{
	g_collisions++;
	fprintf(stderr,
	        "[S2B-SHIM-COLLIDE] /mmu %s claims/maps [0x%08x,0x%08x) overlapping the "
	        "reserved r5-shim page [0x%08x,0x%08x) - STOP (Stop-rule #13)\n",
	        method, base, base + (size ? size : 1), g_shim_entry, g_shim_entry + 0x1000u);
	if (g_stop_fn) g_stop_fn();                  /* live boot: abort(); test: NULL */
	return TRAMP_OFCI_MMU_COLLIDE;
}

/* ---- /mmu RECORDING STUB (NON-ACCEPTANCE; real backend owed to S1) ---------- */
static int mmu_backend(void *opaque, const char *method, of_ihandle ih,
                       const of_cell *in, int n_in, of_cell *out, int n_out)
{
	(void)opaque;
	/* Log every request - the recording half of the stub. */
	fprintf(stderr, "[S2B-MMU-STUB] /mmu %s ih=%u n_in=%d n_out=%d", method, (unsigned)ih, n_in, n_out);
	for (int i = 0; i < n_in; i++)
		fprintf(stderr, " in[%d]=0x%08x", i, (uint32_t)in[i]);
	fprintf(stderr, "  (NON-ACCEPTANCE recording stub - real /mmu owed to S1)\n");

	if (strcmp(method, "translate") == 0) {
		/* translate ( virt -- false | phys mode true ): MINIMALLY-REAL V=P.
		 * Apple OF /mmu `translate` returns THREE method-result cells on success
		 * (phys, mode, and a success boolean true=-1), or a single `false` on a
		 * miss. The CIF rets array is [catch, phys, mode, flag] (the topmost Forth
		 * result -> the LAST rets cell). The real 9.0.1 Trampoline calls translate
		 * with n_rets=4 (n_out=4 here for EVERY call, proven by NS_M18_OFCI_TRACE
		 * 2026-06-15). TWO guest consumers read the out-cells differently:
		 *   (a) boot-info / RAM-descriptor builder takes phys from out[1], mode from
		 *       out[2], BRANCHES on a trailing success flag in out[3] (07003fa1: an
		 *       unwritten/garbage out[3] -> discard every result -> rfi srr0==0 ->
		 *       SIGSEGV at phys 0).
		 *   (b) the interrupt-controller vectormasktable builder (consumer 0x202c58,
		 *       call-method marshaller 0x20dcc0) routes the out[3] cell to
		 *       r4 = &G->[0xa8] EXPECTING phys. The 0x011830a8 watchpoint proved
		 *       out[3] (NOT out[1]) lands in [0xa8]; with out[3]==0xffffffff the IC
		 *       walked a -1 sentinel -> lwz r30,0(0xffffffff) trap at 0x2031e4.
		 * RECONCILE: write phys into out[3] on a hit. (b) gets the phys it routes to
		 * [0xa8]; (a)'s branch still sees a Forth-truthy (nonzero) cell since phys is
		 * nonzero for every real aperture address. out[1]=phys / out[2]=mode UNCHANGED
		 * (reader (a)'s out[1] phys = the known-good post-07003fa1 value). A miss
		 * writes out[3]=0 (false) so (a) still discards a NOT-MAPPED translate.
		 * If virt is in a guest RAM/ROM identity aperture -> phys=virt with a
		 * cacheable-RW mode. Else -> NOT-MAPPED (phys=0, mode=0, flag=false) and a
		 * distinct log: we do NOT fabricate a PA for an address outside the V=P
		 * regime (Stop-rule #2/#3). A NOT-MAPPED hit here is itself the FINDING that
		 * the Trampoline/NK has moved past identity -> S1's live paged MMU is owed. */
		uint32_t virt = (n_in >= 1) ? (uint32_t)in[0] : 0;
		g_translate_calls++;
		uint32_t rec_phys = 0, rec_mode = 0;
		const char *stub_label = "?";   /* /mmu=S1 shadow: which arm the stub took */
		int stub_has_phys = 0;          /* did the stub produce a phys (identity or map arm)? */
		uint32_t stub_phys = 0;         /* the phys the stub answered (for the AGREE compare) */
		if (mmu_lookup_recorded(virt, &rec_phys, &rec_mode)) {
			/* Honor a recorded (possibly non-identity) /mmu map FIRST. */
			if (n_out >= 2) out[1] = (of_cell)rec_phys;
			if (n_out >= 3) out[2] = (of_cell)rec_mode;
			if (n_out >= 4) out[3] = (of_cell)rec_phys;   /* out[3]=phys: IC marshaller (0x20dcc0) routes this cell to r4=&G->[0xa8]; nonzero phys is also Forth-truthy for the boot-info success branch */
			stub_label = "map"; stub_has_phys = 1; stub_phys = rec_phys;
			fprintf(stderr, "[S2B-MMU-MAP] translate virt=0x%08x -> phys=0x%08x "
			        "mode=0x%08x (recorded map) #%d\n",
			        virt, rec_phys, rec_mode, g_translate_calls);
		} else if (mmu_addr_is_identity(virt)) {
			if (n_out >= 2) out[1] = (of_cell)virt;            /* phys = virt   */
			if (n_out >= 3) out[2] = (of_cell)MMU_MODE_CACHEABLE_RW;
			if (n_out >= 4) out[3] = (of_cell)virt;       /* out[3]=phys (V=P => phys=virt): IC marshaller routes this cell to r4=&G->[0xa8]; nonzero phys is also Forth-truthy for the boot-info success branch */
			stub_label = "identity"; stub_has_phys = 1; stub_phys = virt;
			fprintf(stderr, "[S2B-MMU-MINREAL] translate virt=0x%08x -> phys=0x%08x "
			        "mode=0x%02x (V=P identity, bringup) #%d\n",
			        virt, virt, MMU_MODE_CACHEABLE_RW, g_translate_calls);
		} else {
			if (n_out >= 2) out[1] = (of_cell)0;               /* no phys       */
			if (n_out >= 3) out[2] = (of_cell)0;               /* no mode       */
			if (n_out >= 4) out[3] = (of_cell)0;               /* flag = false  */
			stub_label = "notmapped"; stub_has_phys = 0;
			fprintf(stderr, "[S2B-MMU-MINREAL] translate virt=0x%08x -> NOT-MAPPED "
			        "(outside V=P aperture RAM[0x%08x,+0x%08x)/ROM[0x%08x,+0x%08x); "
			        "live (SR/BAT/SDR1) MMU owed to S1) #%d\n",
			        virt, g_ram_base, g_ram_size, g_rom_base, g_rom_size,
			        g_translate_calls);
		}
		/* /mmu=S1 SHADOW-VERIFY (NS_M18_MMU_S1, default-OFF, non-behavioral). Ask the S1 pml
		 * classifier what it would return for this same EA and log AGREE/DIVERGE beside the
		 * stub's answer. HOST-side cross-check inside the OF-CI callback — it does NOT make pml
		 * the live authority for guest accesses (that is the interp consult, vm.hpp; the JIT
		 * MMU gap is still open). FALSIFIER (slice 2): whenever the stub produces a phys (its
		 * identity arm OR its recorded-map arm), pml_route must return that SAME phys — AGREE;
		 * a mismatch is DIVERGE. The stub's NOT-MAPPED arm has no phys to compare (pml routing
		 * for out-of-aperture EAs is owed to a later slice), so it logs SHADOW. */
		if (mmu_s1_shadow_on()) {
			uint32_t pa_pml = virt;
			pml_regime_t reg = pml_route(pml_live(), virt, &pa_pml);
			const char *pml_label = (reg == PML_SOFTMMU) ? "SOFTMMU" : "IDENTITY";
			const char *verdict;
			if (stub_has_phys)
				verdict = (pa_pml == stub_phys) ? "AGREE" : "DIVERGE";
			else
				verdict = "SHADOW";   /* stub NOT-MAPPED arm: pml out-of-aperture routing owed later */
			fprintf(stderr, "[S2B-MMU-S1] translate virt=0x%08x stub=%s pml=%s pa=0x%08x %s\n",
			        virt, stub_label, pml_label, pa_pml, verdict);
		}
		return 0;
	}
	if (strcmp(method, "claim") == 0) {
		/* claim (virt size align -- catch base): return the requested base. */
		uint32_t base = (n_in >= 1) ? (uint32_t)in[0] : 0;
		uint32_t size = (n_in >= 2) ? (uint32_t)in[1] : 1;
		if (range_hits_shim(base, size))
			return shim_collide(method, base, size);
		if (n_out >= 2) out[1] = (of_cell)base;     /* base = requested */
		return 0;
	}
	if (strcmp(method, "map") == 0) {
		/* Apple /mmu map ( mode size virt phys -- ) : RECORD the (virt,phys,size,
		 * mode) so a later translate honors it. Arg order pinned from the real
		 * Trampoline trace: the claim that precedes the map returns virt=in[2],
		 * size=in[1]; phys=in[3] is the (MMIO/RAM) physical base, mode=in[0] the
		 * WIMG+PP (0x2a = cache-inhibited+guarded for an MMIO window). The earlier
		 * (phys virt size mode) reading mislabeled mode as phys.
		 *
		 * A phys==virt map is the identity no-op the NATMEM page already provides.
		 * A phys!=virt map is the FIRST real V=P divergence (e.g. low virt -> MMIO
		 * phys): we RECORD it in g_maps so translate returns the recorded phys. We
		 * do NOT remap host pages here (that is S1's live window) — this is OF-level
		 * map fidelity only (NON-ACCEPTANCE). Tripwire fires on a virtual range
		 * overlapping the reserved shim page. */
		uint32_t mode = (n_in >= 1) ? (uint32_t)in[0] : 0;
		uint32_t size = (n_in >= 2) ? (uint32_t)in[1] : 1;
		uint32_t virt = (n_in >= 3) ? (uint32_t)in[2] : 0;
		uint32_t phys = (n_in >= 4) ? (uint32_t)in[3] : 0;
		g_map_calls++;
		if (range_hits_shim(virt, size))
			return shim_collide(method, virt, size);
		if (g_map_count < MMU_MAP_MAX) {
			g_maps[g_map_count].virt = virt; g_maps[g_map_count].phys = phys;
			g_maps[g_map_count].size = size; g_maps[g_map_count].mode = mode;
			g_map_count++;
		} else {
			/* FAIL LOUD: accepting-and-dropping a map silently strands its virtual
			 * range on the V=P identity/NOT-MAPPED path — a later translate would
			 * return the wrong (identity) phys instead of the recorded non-identity
			 * one, the exact fidelity S1's live MMU will be validated against. Never
			 * silently drop: trip the stop hook (live boot abort; test = NULL). */
			fprintf(stderr, "[S2B-MMU-OVERFLOW] /mmu map table full (%d/%d): "
			        "virt=0x%08x -> phys=0x%08x size=0x%08x dropped - STOP "
			        "(raise MMU_MAP_MAX or evict)\n",
			        g_map_count, MMU_MAP_MAX, virt, phys, size);
			if (g_stop_fn) g_stop_fn();
			return TRAMP_OFCI_MMU_COLLIDE;
		}
		fprintf(stderr, "[S2B-MMU-MAP] map virt=0x%08x -> phys=0x%08x size=0x%08x "
		        "mode=0x%08x (%s; recorded #%d/%d) #%d\n",
		        virt, phys, size, mode,
		        (phys == virt) ? "V=P identity" : "NON-IDENTITY",
		        g_map_count, MMU_MAP_MAX, g_map_calls);
		/* /mmu=S1 first-slice: shadow-ingest the OF map into the pml side table (the frozen
		 * shared interface). Record-only today; pml_translate routing is the next slice. */
		if (mmu_s1_shadow_on())
			pml_record_of_map(pml_live(), virt, phys, size, mode);
		return 0;
	}
	/* Any other /mmu method is still recorded; benign ok. */
	return 0;
}

/* ---- disk S4 STUB + HLE-serve SPIKE (#101 disk lane, issue #183) ------------
 *
 * TRACER (NS_M18_DISK_TRACE, default-OFF) — the plan's G1 instrument. Logs every
 * OF-CI disk call ([DISK] tag: method + all in-cells) so guest-initiated disk I/O
 * at the OF layer is directly MEASURABLE, not inferred from absence.
 *
 * SERVE SPIKE (NS_M18_DISK_SERVE, default-OFF; implies trace) — the faithful
 * HLE-serve at the DESIGNED OF-CI disk read-blocks extension point. On a read-blocks
 * it opens the explicitly attached host medium (`NS_M18_DISK_ISO`), reads
 * the requested absolute sectors, and serves the REAL host bytes into the guest buffer
 * via the registered writer hook (set from the launch seam). This serves host-medium
 * sectors the guest mounts — a designed extension point (SheepShaver's OldWorld .Disk
 * boot is the existence proof) — NOT a forge of guest-computed state (CGRP/KDP/NR/CFM).
 *
 * TU-PURITY: the guest write goes through g_guest_writer (registered by the emulator).
 * The standalone wiring test never sets it -> serve logs [DISK-SERVE-NOWRITER] and
 * moves no bytes. ISO access is plain stdio (pure). Both gates OFF => byte-identical
 * to the historical S4 stub (the getenv reads are the only added work).
 *
 * OF read-blocks arg order (Apple CHRP `read-blocks ( addr block# #blocks -- #read )`):
 * INFERRED in[0]=buffer(guest phys), in[1]=block#, in[2]=#blocks. All in-cells are
 * logged so a live call self-corrects the assumption. NEVER YET EXERCISED on HEAVY
 * (measured: the OF-CI disk backend is not called at all — the park is upstream). */

#define DISK_SECTOR_BYTES 512u
static tramp_ofci_guest_writer_fn g_guest_writer = NULL;
void tramp_ofci_set_guest_writer(tramp_ofci_guest_writer_fn fn) { g_guest_writer = fn; }

static int disk_serve_on(void)
{
	return MachineDiskServeEnabled() ? 1 : 0;
}
static int disk_trace_on(void)
{
#if NS_ENABLE_DIAGNOSTICS
	static int cached = -1;
	if (cached < 0) {
		const char *e = getenv("NS_M18_DISK_TRACE");
		cached = ((e && *e && strcmp(e, "0") != 0) || disk_serve_on()) ? 1 : 0;
	}
	return cached;
#else
	return disk_serve_on();
#endif
}
/* The host medium for the OF byte-stream disk-serve (NS_M18_DISK_ISO). NOTE: this is a
 * SEPARATE backend from the ATA disk model (dev_ata.cpp, NS_M18_ATA_IMAGE) — the two are
 * different paths and must not be conflated (the HEAVY .ATALoad mount reads the ATA
 * image; this serves OF read-blocks for the trampoline boot-file preload). Media-format
 * matrix (APM vs bare-HFS vs ISO/CD) + how each boots: docs/newworld-boot/
 * BOOT-MEDIA-FORMATS.md. */
static const char *disk_iso_path(void)
{
	return MachineDiskIsoPathRaw();
}

/* Read `count` sectors starting at absolute `block` from the host boot medium into
 * `out` (at most `outsz` bytes). Returns bytes read, or 0 on open/seek failure. This
 * is the medium-transport primitive shared by the OF-CI read-blocks serve (below) and
 * the S-B.2 boot-file stager (the OF-side pre-load the R2 oracle boot pinned:
 * docs/planning/newsheep/2026-07-04-oracle-bootload-mechanism.md). Pure stdio, no
 * emulator dep. NOT a forge: it moves real host-medium sectors the guest mounts. */
int tramp_ofci_disk_read_sectors(uint32_t block, uint32_t count,
                                 unsigned char *out, size_t outsz)
{
	const char *path = disk_iso_path();
	if (!path) {
		/* The backing volume is part of the ROM/System pairing.  Guessing the old
		 * developer-machine 9.2.1 path here can make a profile boot the wrong System
		 * successfully, so absence is an explicit configuration failure. */
		fprintf(stderr, "[DISK-MEDIA-MISSING] NS_M18_DISK_ISO is required; "
		        "no default NewWorld boot medium is selected\n");
		return 0;
	}
	FILE *f = fopen(path, "rb");
	if (!f) {
		fprintf(stderr, "[DISK-READ-FAIL] cannot open host medium '%s'\n", path);
		return 0;
	}
	if (count == 0) count = 1;
	unsigned long off = (unsigned long)block * DISK_SECTOR_BYTES;
	size_t want = (size_t)count * DISK_SECTOR_BYTES;
	if (want > outsz) want = outsz;             /* clamp to caller's buffer */
	size_t got = 0;
	if (fseek(f, (long)off, SEEK_SET) == 0)
		got = fread(out, 1, want, f);
	fclose(f);
	return (int)got;
}

/* Read `count` sectors starting at absolute `block` from the host medium; serve the
 * bytes into the guest buffer via the writer hook. Logs the first-sector 2-byte
 * signature (host-medium proof) and the destination. */
static void disk_serve_read(uint32_t buf, uint32_t block, uint32_t count)
{
	if (count == 0) count = 1;
	if (count > 256) count = 256;               /* spike clamp: bound the buffer */
	static unsigned char sec[256u * DISK_SECTOR_BYTES];
	unsigned long off = (unsigned long)block * DISK_SECTOR_BYTES;
	size_t want = (size_t)count * DISK_SECTOR_BYTES;
	size_t got = (size_t)tramp_ofci_disk_read_sectors(block, count, sec, sizeof sec);
	if (got == 0) {
		/* open/seek failure already logged by the primitive; keep the serve-path
		 * FAIL line for log-grep continuity. */
		fprintf(stderr, "[DISK-SERVE-FAIL] host medium read returned 0 bytes "
		        "(block=%u count=%u)\n", block, count);
		return;
	}
	fprintf(stderr, "[DISK-SERVE] read block=%u count=%u off=0x%lx -> %zu/%zu bytes "
	        "sig=%02x%02x ('%c%c') buf=0x%08x medium='%s'\n",
	        block, count, off, got, want, sec[0], sec[1],
	        (sec[0] >= 0x20 && sec[0] < 0x7f) ? sec[0] : '.',
	        (sec[1] >= 0x20 && sec[1] < 0x7f) ? sec[1] : '.', buf, disk_iso_path());
	if (g_guest_writer) {
		if (!g_guest_writer(buf, sec, (uint32_t)got))
			fprintf(stderr, "[OFCI-GUEST-WRITE-FAIL] guest writer refused %zu bytes at 0x%08x\n",
			        got, buf);
	} else
		fprintf(stderr, "[DISK-SERVE-NOWRITER] no guest writer registered "
		        "(standalone TU) - %zu host bytes read but not moved to 0x%08x\n",
		        got, buf);
}

/* OpenBIOS's ADB keyboard method is `( -- keymap )`: it returns a pointer to
 * a 32-byte (256-bit) table, not a Boolean success token (drivers/adb_kbd.c).
 * OpenBIOS deliberately leaves that table zero while its ADB input mapping is
 * undecided, so this early firmware map likewise reports no held keys.  That
 * does NOT establish a live host-input mapping; it only supplies the OF-owned
 * startup object the Trampoline asked for. */
#define OFCI_KEYMAP_BYTES 32u
static of_ci_context *g_keymap_ctx = NULL;
static uint32_t g_keymap_addr = 0;

static int keyboard_backend(void *opaque, const char *method, of_ihandle ih,
                            const of_cell *in, int n_in, of_cell *out, int n_out)
{
	(void)method; (void)in; (void)n_in;
	of_ci_context *ctx = (of_ci_context *)opaque;
	if (n_out >= 2)
		out[1] = 0; /* a failed call must not leave a stale guest pointer behind */
	/* The method belongs to the keyboard instance alone.  Do not make a disk or
	 * NVRAM handle appear to own input state merely because it shares the name. */
	if (!of_ci_ihandle_is_node(ctx, ih, "keyboard") || n_out < 2)
		return OF_CI_FAIL;
	/* Refuse before allocating: an output pointer without guest bytes is a forge. */
	if (!g_guest_writer)
		return OF_CI_FAIL;
	if (g_keymap_ctx != ctx) {
		g_keymap_ctx = ctx;
		g_keymap_addr = 0;
	}
	if (!g_keymap_addr) {
		static const unsigned char empty_keymap[OFCI_KEYMAP_BYTES] = { 0 };
		uint32_t previous_next;
		uint32_t addr = of_ci_reserve_guest_buffer(ctx, OFCI_KEYMAP_BYTES, 4,
		                                           &previous_next);
		if (!addr)
			return OF_CI_FAIL;
		if (!g_guest_writer(addr, empty_keymap, sizeof(empty_keymap))) {
			/* The address is not public until the bytes landed.  It is therefore
			 * safe to roll back this exact tail reservation, including pre-alignment
			 * padding; a retry must not drift the firmware allocation map after a
			 * rejected publication. */
			of_ci_rollback_guest_buffer(ctx, previous_next, addr,
			                            OFCI_KEYMAP_BYTES);
			return OF_CI_FAIL;
		}
		g_keymap_addr = addr;
	}
	out[1] = (of_cell)g_keymap_addr;
	return 0;
}

static int disk_backend(void *opaque, const char *method, of_ihandle ih,
                        const of_cell *in, int n_in, of_cell *out, int n_out)
{
	(void)opaque; (void)ih;
	if (disk_trace_on()) {
		fprintf(stderr, "[DISK] of-ci disk %s ih=%u n_in=%d n_out=%d",
		        method, (unsigned)ih, n_in, n_out);
		for (int i = 0; i < n_in; i++)
			fprintf(stderr, " in[%d]=0x%08x", i, (uint32_t)in[i]);
		fprintf(stderr, "\n");
	} else {
		fprintf(stderr, "[S2B-DISK-STUB] disk %s (S4 deferred - NK reached before disk "
		        "IM-init matters)\n", method);
	}
	if (strcmp(method, "block-size") == 0) {
		if (n_out >= 2) out[1] = (of_cell)DISK_SECTOR_BYTES;   /* plausible block size */
	} else if (strcmp(method, "read-blocks") == 0 && disk_serve_on()) {
		/* INFERRED arg order addr/block#/#blocks; all cells logged above. */
		uint32_t buf   = (n_in >= 1) ? (uint32_t)in[0] : 0;
		uint32_t block = (n_in >= 2) ? (uint32_t)in[1] : 0;
		uint32_t count = (n_in >= 3) ? (uint32_t)in[2] : 1;
		disk_serve_read(buf, block, count);
		if (n_out >= 2) out[1] = (of_cell)count;               /* #blocks read */
	}
	/* write-blocks + gate-OFF read-blocks: benign ok, no data moved. */
	return 0;
}

/* ---- display NO-OP RESOLVE --------------------------------------------------- */
static int display_backend(void *opaque, const char *method, of_ihandle ih,
                           const of_cell *in, int n_in, of_cell *out, int n_out)
{
	(void)opaque; (void)ih; (void)in; (void)n_in;
	if (strcmp(method, "dimensions") == 0) {
		if (n_out >= 2) out[1] = (of_cell)640;
		if (n_out >= 3) out[2] = (of_cell)480;
	}
	/* set-colors/fill-rectangle/draw-rectangle: no-op ok (resolve, no framebuffer). */
	return 0;
}

/* ---- instantiate-rtas MINIMAL STUB ------------------------------------------ */
static int rtas_backend(void *opaque, const char *method, of_ihandle ih,
                        const of_cell *in, int n_in, of_cell *out, int n_out)
{
	(void)opaque; (void)ih; (void)method; (void)in; (void)n_in;
	/* instantiate-rtas (real-base -- catch rtas-base): minimal handle. */
	if (n_out >= 2) out[1] = (of_cell)0;            /* rtas base placeholder */
	return 0;
}

int tramp_ofci_install_backends(of_ci_context *ctx)
{
	if (!ctx) return 0;
	/* A restart destroys and recreates its OF context; malloc may reuse the same
	 * host address, so pointer equality alone cannot carry the old session's map. */
	g_keymap_ctx = ctx;
	g_keymap_addr = 0;
	static const struct { const char *m; of_call_method_fn fn; } TBL[] = {
		/* /mmu recording stub */
		{ "translate",        mmu_backend },
		{ "claim",            mmu_backend },
		{ "map",              mmu_backend },
		/* disk S4 stub */
		{ "read-blocks",      disk_backend },
		{ "write-blocks",     disk_backend },
		{ "block-size",       disk_backend },
		/* display no-op resolve */
		{ "dimensions",       display_backend },
		{ "set-colors",       display_backend },
		{ "fill-rectangle",   display_backend },
		{ "draw-rectangle",   display_backend },
		/* RTAS minimal stub */
		{ "instantiate-rtas", rtas_backend },
		/* OpenBIOS ADB keyboard `( -- keymap )` contract. */
		{ "get-key-map",      keyboard_backend },
	};
	int n = 0;
	for (unsigned i = 0; i < sizeof(TBL) / sizeof(TBL[0]); i++)
		if (of_ci_register_method(ctx, TBL[i].m, TBL[i].fn,
		                          TBL[i].fn == keyboard_backend ? ctx : NULL)) n++;
	return n;
}
