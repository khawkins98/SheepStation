/*
 *  openfirmware_ci.cpp - OF-CI callback + Core99 device-tree model (NS_M18 S2a).
 *
 *  NOTE: as of NS_M18 S2b T4 this TU IS linked into the SheepShaver binary; its
 *  only live consumer is the gated newworld launch seam (sheepshaver_glue.cpp),
 *  which binds of_ci_callback + a Core99 context into the r5 marshalling shim
 *  behind NS_M18_TRAMPOLINE (default OFF). At default-OFF it is unreachable.
 *
 *  See openfirmware_ci.h for scope. The call-method backends are injected by
 *  trampoline_ofci_backends.cpp (T4); /mmu is a NON-ACCEPTANCE recording stub.
 *
 *  Dispatch surface (statically closed per FINDINGS-trampoline-re Q0-A/B,
 *  re-pinned in FINDINGS-s2a-ofci-dt.md):
 *    - 21 direct services
 *    - 14 call-method names (resolved via the call-method service against an
 *      INJECTED backend; an unregistered method counts UNRESOLVED so the gate is
 *      not vacuous)
 *    - 3 interpret literals: key? / key / reset-all
 *
 *  The Core99 device tree is built with CANONICAL, unit-addressed node names
 *  (mac-io@c, interrupt-controller@40000, ...) so that finddevice's component-
 *  wise unit-address-INSENSITIVE match (ADV-1) is genuinely exercised by the
 *  short static spellings the test issues.
 *
 *  TARGET MACHINE (pinned 2026-07-09, PR #211): PowerMac3,1 = "Sawtooth" =
 *  Power Mac G4 (AGP Graphics) -- a G4 (MPC7400) + UniNorth/KeyLargo "Core99"
 *  machine. This matches our emulated CPU: mfpvr returns 0x000c0000 (7400,
 *  AltiVec-capable) and the real boot executes AltiVec (the #101 vperm path).
 *  It is deliberately NOT the Blue-and-White G3 (that is PowerMac1,1 =
 *  "Yosemite", a 750 with no AltiVec) -- that would contradict our CPU. Hence
 *  "core99" in the builder name, keylargo mac-io, and /cpus/PowerPC,G4@0.
 */
#include "openfirmware_ci.h"
#include <algorithm>
#include "trampoline_loader.h"   /* TRAMP_SHIM_ENTRY (macro only — no link dep) */
#include "ns_diagnostics_gate.h"
#include "machine_profile.h"     /* S40 stage-1: MachineProfileIsNewWorld() */
#include "dev_pci_config.h"      /* #331 measured ATI identity probe */
#include "dev_gmac.h"            /* #2670 GMAC station address shared with the model */
#include "dev_ata.h"             /* ATA_ENV_DISK_DMA / AtaDiskDmaEnvEnabled (header-only) */
#include "s40_min_ndrv.h"        /* S40 stage-1: minimal CFM PEF 'ndrv' blob */
#include "ofci_claim_epoch_observer.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

/* PR #211 / issue #194 -- OF-CI /cpus value fidelity. Publishing the emulator's
 * ACTUAL CPU/clock parameters requires the global machine descriptors defined in
 * Unix/main_unix.cpp and declared in main.h (PVR, CPUClockSpeed, BusClockSpeed,
 * TimebaseSpeed). main.h uses the SheepShaver uint32/int64 typedefs, which come
 * from sysdeps.h -- so we pull sysdeps.h first. This mirrors the include pattern
 * already used by the sibling trampoline_loader.cpp in this directory. */
#include "sysdeps.h"
#include "main.h"
#include "video.h"
#include "ns_cpu_model.h"

#include <stdarg.h>
#include "ns_trace_buffer.h"   /* investigation-tooling item 2: VBL-safe buffered NS_OFCI_TRACE=buf */

/* #212 / s376 (NS_M18_POWERMGR_PARCEL, default-ON for NewWorld): the corrected via-cuda
 * PowerMgrPlugin device-matched prop-parcel producer needs PrefsFindString("rom")
 * (locate the user's ROM asset) + decode_lzss (decompress the real parcel PEF).
 * Both are already used by the sibling trampoline_loader.cpp; rom_decode.hpp is
 * header-only. See ofci_powermgr_parcel_on() for the full WHY. */
#include "prefs.h"
#include "rom_decode.hpp"
#include "ether_ndrv_patch.h"
#include "machine_profile.h"
#include "dev_display.h"

/*
 * The established SheepShaver native display NDRV. NewWorld deliberately
 * skips the classic PatchNameRegistry publisher, so the authoritative PCI
 * display node carries the same guest driver directly.
 */
static const uint8_t sheep_video_ndrv[] = {
#include "../VideoDriverNativeStub.i"
};

/* ---------------------------------------------------------------------------
 * #1366 E1 (EXPERIMENTAL SCAFFOLDING, default OFF) -- inline the native-op
 * escape word into the driver the guest already loaded.
 *
 * WHY.  The NDRV reaches VideoDoDriverIO by loading XLM_VIDEO_DOIO (low memory
 * 0x28d8) and doing an indirect CALL into a 16-byte thunk SheepShaver builds
 * in SheepMem at 0x5058ffc8 -- an address that exists on no real Power
 * Macintosh.  Under guest VM the page tables belong to the guest, which has no
 * reason to map it, so the fetch takes a real ISI (#1358) and #1369 had to
 * declare the region to the instruction realm classifier to get the bridge
 * back.  In plain terms: we made the guest branch to an address only we know
 * about, and then taught the MMU to look the other way.
 *
 * The alternative this measures: put the EmulOp escape word INSIDE the driver
 * code section, which CFM has already loaded into memory the guest maps
 * itself.  NATIVE_AUDIO_DISPATCH already works that way; nothing generalised
 * it.  If it holds for video, #1369's seal is transitional rather than
 * architectural.
 *
 * THE THREE WORDS, and why this is not the one-word patch the review proposed.
 * Measured from the generated PEF, not assumed -- the call site is
 *
 *     code+0x38  80402808   lwz   r2,0x2808(0)   ; emulator TOC  (kept)
 *     code+0x3c  800028d8   lwz   r0,0x28d8(0)   ; XLM_VIDEO_DOIO
 *     code+0x40  7c0903a6   mtctr r0
 *     code+0x44  4e800421   bctrl                ; LINKED, not bctr
 *     code+0x48  9061002c   stw   r3,44(r1)      ; the lifecycle epilogue
 *
 * A FN=1 native op returns to LR, and `bctrl` is precisely what sets LR to
 * code+0x48.  Dropping the escape word straight onto code+0x3c would return to
 * whatever LR the Driver Manager left there and skip the entire rest of
 * DoDriverIO -- this driver is not the three-instruction leaf jump pad it was
 * described as.  So the patch keeps a linked call and lands the escape word at
 * its target:
 *
 *     code+0x3c  48000009   bl   .+8   ; LR = code+0x40, pc = code+0x44
 *     code+0x40  48000008   b    .+8   ; -> code+0x48, the original successor
 *     code+0x44  180010c2   <native op NATIVE_VIDEO_DO_DRIVER_IO, FN=1>
 *
 * LR and CTR were both already clobbered by the original sequence, so no live
 * guest state changes.  The words are located by SEARCHING for the exact
 * triple rather than by a hardcoded offset: a regenerated stub moves the
 * offset, and a silent miss here would look exactly like the experiment
 * falsifying the hypothesis.
 * ------------------------------------------------------------------------- */
static bool video_ndrv_inline_escape_on(void)
{
	return MachineVideoInlineEscapeEnabled();
}

static const uint8_t *video_ndrv_blob(void)
{
	static uint8_t patched[sizeof(sheep_video_ndrv)];
	static int resolved = -1;
	if (resolved >= 0)
		return resolved == 1 ? patched : sheep_video_ndrv;
	resolved = 0;
	if (!video_ndrv_inline_escape_on()) {
		fprintf(stderr, "[VIDEO-INLINE-ESCAPE] NOT-REQUESTED -- the NDRV keeps "
		        "its XLM_VIDEO_DOIO indirect call into the SheepMem thunk\n");
		fflush(stderr);
		return sheep_video_ndrv;
	}
	static const uint8_t want[12] = {
		0x80,0x00,0x28,0xd8, 0x7c,0x09,0x03,0xa6, 0x4e,0x80,0x04,0x21 };
	static const uint8_t give[12] = {
		0x48,0x00,0x00,0x09, 0x48,0x00,0x00,0x08, 0x18,0x00,0x10,0xc2 };
	size_t hits = 0, at = 0;
	for (size_t i = 0; i + sizeof(want) <= sizeof(sheep_video_ndrv); ++i)
		if (memcmp(sheep_video_ndrv + i, want, sizeof(want)) == 0) {
			++hits;
			at = i;
		}
	/* Exactly one occurrence, or refuse loudly.  Patching the wrong copy -- or
	 * none -- would present as "the experiment falsified the hypothesis",
	 * which is the exact failure mode this issue exists to stop. */
	if (hits != 1) {
		fprintf(stderr, "[VIDEO-INLINE-ESCAPE] REFUSED: found %u copies of the "
		        "XLM_VIDEO_DOIO call triple in the %u-byte NDRV (need exactly "
		        "1) -- the stub was regenerated; re-derive the sequence before "
		        "trusting any result from this run\n",
		        (unsigned)hits, (unsigned)sizeof(sheep_video_ndrv));
		fflush(stderr);
		return sheep_video_ndrv;
	}
	memcpy(patched, sheep_video_ndrv, sizeof(patched));
	memcpy(patched + at, give, sizeof(give));
	resolved = 1;
	/* The escape word is a literal here because thunks.h cannot be included in
	 * this translation unit (it pulls the CPU headers the offline
	 * test_openfirmware_ci harness does not have).  It is cross-checked
	 * against the LIVE thunk table in RepublishNativeDriverBridge(), which
	 * already prints the built word -- see its [NATIVE-DRIVER-BRIDGE] receipt
	 * and the [VIDEO-INLINE-ESCAPE] CROSS-CHECK line beside it.  A selector
	 * renumbering therefore cannot pass unnoticed; it just gets caught one
	 * receipt later instead of here. */
	fprintf(stderr, "[VIDEO-INLINE-ESCAPE] ARMED at ndrv+0x%x: "
	        "800028d8/7c0903a6/4e800421 -> 48000009/48000008/180010c2 "
	        "-- confirm the [VIDEO-INLINE-ESCAPE] CROSS-CHECK line before "
	        "reading any result\n", (unsigned)at);
	fflush(stderr);
	return patched;
}

/* This selector changes identity only. It deliberately leaves the existing
 * Rage128 BAR/MMIO carrier in place so the bundled Mac OS driver can reveal
 * the first R100-specific dependency. In plain terms, a driver match is an
 * observation point, not permission to call the card implemented. */
static bool ati_r100_identity_spike_on(void)
{
	return MachineAtiDisplayProbeEnabled() &&
	       MachineAtiR100IdentityEnabled();
}

static bool ati_rage128ps_identity_spike_on(void)
{
	return MachineAtiDisplayProbeEnabled() &&
	       !ati_r100_identity_spike_on() &&
	       MachineAtiRage128PsIdentityEnabled();
}

static const char *ati_probe_node_name(void)
{
	return ati_r100_identity_spike_on() ? "ATY,Rage6ag"
	    : (ati_rage128ps_identity_spike_on() ? "ATY,Rage128Ps" : "ATY,Rage128Pk");
}

static uint32_t ati_probe_device_id(void)
{
	return ati_r100_identity_spike_on() ? PCI_ATI_R100_DISPLAY_DEVICE_ID
	    : (ati_rage128ps_identity_spike_on()
	       ? PCI_ATI_RAGE128PF_DISPLAY_DEVICE_ID : PCI_ATI_DISPLAY_DEVICE_ID);
}

static uint32_t ati_probe_bar0_size(void)
{
	return ati_r100_identity_spike_on() ? PCI_ATI_R100_BAR0_SIZE
	                                    : PCI_ATI_DISPLAY_BAR0_SIZE;
}

static uint32_t ati_probe_bar2_size(void)
{
	return ati_r100_identity_spike_on() ? PCI_ATI_R100_BAR2_SIZE
	                                    : PCI_ATI_DISPLAY_BAR2_SIZE;
}

static const char *ati_probe_unit_name(bool agp)
{
	if (ati_r100_identity_spike_on())
		return agp ? "ATY,Rage6ag@10" : "ATY,Rage6ag@e";
	if (ati_rage128ps_identity_spike_on())
		return agp ? "ATY,Rage128Ps@10" : "ATY,Rage128Ps@e";
	return agp ? "ATY,Rage128Pk@10" : "ATY,Rage128Pk@e";
}

static const char *ati_probe_alias_path(bool agp)
{
	if (ati_r100_identity_spike_on())
		return agp ? "/pci@f0000000/ATY,Rage6ag@10"
		           : "/pci@f2000000/ATY,Rage6ag@e";
	if (ati_rage128ps_identity_spike_on())
		return agp ? "/pci@f0000000/ATY,Rage128Ps@10"
		           : "/pci@f2000000/ATY,Rage128Ps@e";
	return agp ? "/pci@f0000000/ATY,Rage128Pk@10"
	           : "/pci@f2000000/ATY,Rage128Pk@e";
}

/* Load a user-supplied ATI NDRV for an experimental attach arm. ATI's
 * proprietary PEF must not be embedded in NewSheep. This only establishes a
 * bounded PPC PEF header/size contract; callers must identify the matching
 * fragment, so a structurally valid foreign NDRV is never described as exact. */
static bool load_experimental_pef(const char *env_name, const char *tag,
                                      uint8_t **data_out, uint32_t *size_out)
{
	*data_out = NULL;
	*size_out = 0;
	const char *path = getenv(env_name);
	if (!path || !*path) return false;

	FILE *f = fopen(path, "rb");
	if (!f || fseek(f, 0, SEEK_END) != 0) {
		fprintf(stderr, "[%s] cannot open user NDRV '%s'\n", tag, path);
		if (f) fclose(f);
		return false;
	}
	long size = ftell(f);
	if (size < 12 || size > 0x100000 || fseek(f, 0, SEEK_SET) != 0) {
		fprintf(stderr, "[%s] rejecting user NDRV '%s': size=%ld\n", tag,
		        path, size);
		fclose(f);
		return false;
	}
	uint8_t *data = (uint8_t *)malloc((size_t)size);
	bool valid = data && fread(data, 1, (size_t)size, f) == (size_t)size &&
	             memcmp(data, "Joy!peffpwpc", 12) == 0;
	fclose(f);
	if (!valid) {
		fprintf(stderr, "[%s] rejecting user NDRV '%s': "
		        "not a PowerPC PEF header\n", tag, path);
		free(data);
		return false;
	}
	*data_out = data;
	*size_out = (uint32_t)size;
	return true;
}

/* NS_OFCI_TRACE sink. Mode is set once at the first callback: 1 = per-call fprintf(stderr)
 * (the original path — VBL-TOXIC on the HEAVY boot, but byte-identical to before); 2 =
 * append to the in-memory trace ring (ns_trace_buffer), drained once at atexit — NOT
 * VBL-toxic, so per-call OF-CI tracing no longer hangs the Trampoline at the /chosen mmu
 * getprop. The message passed in is BARE (no "[OFCI] " prefix, no newline); each sink adds
 * its own, so mode 1 output is identical to the historical lines. */
static int g_ofci_trace_mode = 0;
static void ofci_trace(const char *fmt, ...)
    __attribute__((format(printf, 1, 2)));
static void ofci_trace(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	if (g_ofci_trace_mode == 2) {
		ns_tracebuf_vprintf("OFCI", fmt, ap);
	} else {
		fputs("[OFCI] ", stderr);
		vfprintf(stderr, fmt, ap);
		fputc('\n', stderr);
	}
	va_end(ap);
}

/* ---------------------------------------------------------------------- */
/* Device-tree data model                                                 */
/* ---------------------------------------------------------------------- */

struct of_prop {
	const char *name;
	const void *data;
	int len;            /* getproplen value */
	bool nonfinal;      /* Q-S2a.3 provisional (interrupt-map / -mask) */
	bool owned;         /* data was malloc'd here (setprop) — free on teardown */
	bool owned_name;    /* name was strdup'd here (setprop new prop) */
	struct of_prop *next;
};

struct of_node {
	const char *name;   /* canonical node name, may carry @unit-address */
	of_phandle phandle;
	struct of_prop *props;
	struct of_node *parent;
	struct of_node *child;     /* first child */
	struct of_node *sibling;   /* next peer */
};

static struct of_node *node_by_phandle(struct of_node *n, of_phandle ph);

#define OF_MAX_METHODS  32
#define OF_MAX_IHANDLES 64

struct of_nvram_state {
    of_nvram_backend backend;
    struct of_node *node;
    bool active, faulted, executed, marshalling;
    unsigned action, index;
    uint64_t position;
    struct of_node *opened;
    struct of_node *property_node;
    struct of_prop *property, *replacement;
    void *ticket, *receipt;
    of_ci_effect_authority allocator, lifecycle;
    of_ci_effect_authority *effect;
    uint64_t effect_ticket;
    unsigned result_cells;
    int callback_result;
    bool started, bound, exit_pending, terminal;
    bool attachment, quiesced, legacy;
};

struct of_ci_context {
    struct of_nvram_state *nvram;

	struct of_node *root;
	of_phandle next_phandle;

	struct {
		const char *name;
		of_call_method_fn fn;
		void *opaque;
	} methods[OF_MAX_METHODS];
	int n_methods;

	struct of_node *ihandles[OF_MAX_IHANDLES]; /* ihandle N -> ihandles[N-1] */
	uint64_t ih_pos[OF_MAX_IHANDLES];          /* per-instance byte offset (seek/read cursor) */
	int n_ihandles;
	int ihandle_reuse_cursor;                  /* round-robin scan start once table fills */

	unsigned unresolved;

	/* S2b/OF-CI early-environment fidelity (NS_M18 trampoline path only):
	 * a per-context /memory reg blob (so the size cell can be set to the real
	 * guest RAMSize without mutating shared static data — the unit test default
	 * stays size=0), and a bump-allocator arena backing the `claim` service. */
	uint8_t reg_memory[8];          /* BE (base, size); pointed-to by /memory reg */
	uint8_t tb_parcels[8];          /* BE (rom_virt, size); exact /rom/macos toolbox key */
	uint32_t mem_size;              /* RAMSize cell mirrored into reg_memory[4..7] */
	uint32_t claim_next;            /* next free guest-physical addr (bump ptr) */
	uint32_t claim_base;            /* arena floor (for reset/diagnostics) */
	uint32_t claim_limit;           /* arena ceiling (0 == unbounded) */
	uint32_t claim_top;             /* #235: top-down cursor (0 == uninit); NS_M18_OFCI_CLAIM_TOPDOWN */
	uint32_t shim_entry;            /* exact bound Trampoline's reserved r5 page */

	/* Optional host-side guest RAM bounds [guest_ram_base, +guest_ram_size) (#2932).
	 * NULL/0 means unconfigured (standalone host tests using stack buffers). */
	const uint8_t *guest_ram_base;
	size_t guest_ram_size;
};

/* ---- node / property construction ------------------------------------ */

static struct of_node *node_new(of_ci_context *ctx, const char *name)
{
	struct of_node *n = (struct of_node *)calloc(1, sizeof(*n));
	n->name = name;
	n->phandle = ctx->next_phandle++;
	return n;
}

static struct of_node *node_add_child(struct of_node *parent, struct of_node *child)
{
	child->parent = parent;
	/* append to keep a stable, source-ordered sibling list (nextprop/peer
	 * walks then see a deterministic order) */
	if (!parent->child) {
		parent->child = child;
	} else {
		struct of_node *s = parent->child;
		while (s->sibling) s = s->sibling;
		s->sibling = child;
	}
	return child;
}

static struct of_prop *node_add_prop(struct of_node *n, const char *name,
                                     const void *data, int len, bool nonfinal)
{
	struct of_prop *p = (struct of_prop *)calloc(1, sizeof(*p));
	if (!p) return NULL;
	p->name = name;
	p->data = data;
	p->len = len;
	p->nonfinal = nonfinal;
	/* append (source order) */
	if (!n->props) {
		n->props = p;
	} else {
		struct of_prop *q = n->props;
		while (q->next) q = q->next;
		q->next = p;
	}
	return p;
}

static void node_add_str(struct of_node *n, const char *name, const char *val)
{
	node_add_prop(n, name, val, (int)strlen(val) + 1, false);
}

/* big-endian reg/cell tuples stored as static byte blobs (host-built once) */
static void node_add_cells(struct of_node *n, const char *name,
                           const void *cells, int len)
{
	node_add_prop(n, name, cells, len, false);
}

/* add a 4-byte big-endian ihandle cell as an owned property (freed in
 * node_free). Used to publish the /chosen instance-handle contract. */
static void node_add_ihandle(struct of_node *n, const char *name, of_ihandle ih)
{
	uint8_t *cell = (uint8_t *)malloc(4);
	cell[0] = (uint8_t)(ih >> 24); cell[1] = (uint8_t)(ih >> 16);
	cell[2] = (uint8_t)(ih >> 8);  cell[3] = (uint8_t)(ih);
	node_add_prop(n, name, cell, 4, true);
}

/* add a 4-byte big-endian cell as an OWNED property (freed in node_free). Used
 * for runtime-valued cells such as interrupt-parent = the PIC's dynamic phandle. */
static void node_add_cell32(struct of_node *n, const char *name, uint32_t v)
{
	uint8_t *cell = (uint8_t *)malloc(4);
	cell[0] = (uint8_t)(v >> 24); cell[1] = (uint8_t)(v >> 16);
	cell[2] = (uint8_t)(v >> 8);  cell[3] = (uint8_t)(v);
	node_add_prop(n, name, cell, 4, false);
	struct of_prop *p = n->props;
	while (p && p->next) p = p->next;      /* node_add_prop appends at the tail */
	if (p) p->owned = true;
}

/* Like node_add_cell32, generalized to an N-cell OWNED property (freed in
 * node_free). Used for multi-cell PCI reg/assigned-addresses tuples whose
 * values (screen_base, FB size) are only known at runtime -- unlike the
 * REG_* static byte arrays elsewhere in this file, which are compile-time
 * constants. #328 Stage-C v5 (/display PCI identity). */
static void node_add_cellsN(struct of_node *n, const char *name, const uint32_t *cells, int count)
{
	uint8_t *buf = (uint8_t *)malloc((size_t)count * 4);
	if (!buf) return;
	for (int i = 0; i < count; i++) {
		buf[i * 4 + 0] = (uint8_t)(cells[i] >> 24);
		buf[i * 4 + 1] = (uint8_t)(cells[i] >> 16);
		buf[i * 4 + 2] = (uint8_t)(cells[i] >> 8);
		buf[i * 4 + 3] = (uint8_t)(cells[i]);
	}
	node_add_prop(n, name, buf, count * 4, false);
	struct of_prop *p = n->props;
	while (p && p->next) p = p->next;
	if (p) p->owned = true;
}

/* forward decl: opens an instance handle for a DT node (defined below). */
static of_ihandle ihandle_open(of_ci_context *ctx, struct of_node *n);

static void node_free(struct of_node *n)
{
	if (!n) return;
	struct of_prop *p = n->props;
	while (p) {
		struct of_prop *q = p->next;
		if (p->owned) free((void *)p->data);
		if (p->owned_name) free((void *)p->name);
		free(p);
		p = q;
	}
	struct of_node *c = n->child;
	while (c) { struct of_node *s = c->sibling; node_free(c); c = s; }
	free(n);
}

/* ---------------------------------------------------------------------- */
/* Core99 device-tree construction                                        */
/* ---------------------------------------------------------------------- */

/* reg / cell blobs: stored big-endian (DT convention). Built as static arrays
 * so their addresses outlive of_ci_create_core99(). */
static const uint8_t REG_MEMORY[8]   = {0,0,0,0, 0,0,0,0}; /* (physical 0, RAMSize placeholder) */
static const uint8_t REG_ROM[8]      = {0x50,0,0,0, 0,0x50,0,0}; /* (0x50000000, 0x500000) */
/* Core99 UniNorth PCI host aperture.  StartLib resolves /chosen/bootpath one
 * component at a time through the live Name Registry: the `pci@f2000000`
 * component is name="pci" plus this `reg` address, not the OF node-name text.
 * A real PowerBook6,4 publishes <0xf2000000 0x02000000> on this node
 * (tools/oracle-corpus/of-devicetree-powerbook6-4-ioreg.txt). */
static const uint8_t REG_PCI[8]      = {0xF2,0,0,0, 0x02,0,0,0}; /* (0xF2000000, 0x02000000) */
static const uint8_t REG_PCI_AGP[8]  = {0xF0,0,0,0, 0x02,0,0,0}; /* (0xF0000000, 0x02000000) */
static const uint8_t REG_MACIO[8]    = {0xF3,0,0,0, 0,0x08,0,0}; /* (0xF3000000, 0x80000) */
/* #112 S2: OpenPIC reg WITH size (base 0xF3040000, size 0x40000) so the harvest
 * can derive OpenPICBaseAddr (Hnfo+0x18); AAPL,address = the same logical base. */
static const uint8_t REG_OPENPIC8[8] = {0xF3,0x04,0,0, 0,0x04,0,0};
static const uint8_t OPENPIC_ADDR[4] = {0xF3,0x04,0,0};
/* Per-device OpenPIC source numbers (QEMU-INTERRUPT-MAP §B.3, wiring-stable):
 * Cuda/VIA 0x19 (60Hz tick), ESCC-A/B 0x25/0x24, IDE0/1 0x0d/0x0e, GMAC 0x1c. */
static const uint8_t IRQ_CUDA[4]     = {0,0,0,0x19};
static const uint8_t IRQ_ESCC[8]     = {0,0,0,0x25, 0,0,0,0x24};
static const uint8_t IRQ_IDE[8]      = {0,0,0,0x0d, 0,0,0,0x0e};
/* #284: the REAL 2-cell {source#, sense} encoding. open-pic is a 2-cell interrupt
 * domain (#interrupt-cells=2) -- MEASURED against the PowerMac3,1 ofctl reference
 * (oracle-corpus/of-devicetree-powermac31-ofctl.json: "#interrupt-cells" = 00000002,
 * flagged by `make of-audit` as a value mismatch). We were serving 1 cell, so every
 * child's interrupt tuple was HALF a tuple and the sense cell did not exist.
 * SENSE VALUES from a real Apple KeyLargo dump (oracle-corpus/
 * of-devicetree-powerbook6-4-ioreg.txt): via-pmu@16000 interrupts = <00000019
 * 00000001> -- source 0x19, sense 1 = LEVEL. Every device IRQ line there is sense=1;
 * only GPIO/DMA sub-channels are sense=0. That matches the hardware: a 6522's IRQ
 * output is an open-drain LEVEL line by the chip's design, not an edge. */
static const uint8_t IRQ_CUDA2[8]    = {0,0,0,0x19, 0,0,0,1};              /* level  */
static const uint8_t IRQ_EXTINT_GPIO1_2[8] = {0,0,0,0x2f, 0,0,0,1};        /* level  */
static const uint8_t REG_GPIO[8]     = {0xF3,0x00,0x00,0x50, 0,0,0,0x30};  /* (0xF3000050, 0x30) */
static const uint8_t GPIO_ADDR[4]    = {0xF3,0x00,0x00,0x50};
static const uint8_t GPIO1_ADDR[4]   = {0xF3,0x00,0x00,0x59};
static const uint8_t REG_GPIO1[4]    = {0,0,0,9};
/* #329 Core99 UniNorth host bridge (0xF8000000, 16 MiB window) and KeyLargo
 * CPU/timebase/interrupt GPIO offsets relative to mac-io (0xF3000000), from
 * Linux arch/powerpc/include/asm/{keylargo.h,uninorth.h} and feature.c/smp.c:
 *   soft-reset CPU0 = 0x5b (KEYLARGO_GPIO_EXTINT_0 + 0x03)
 *   timebase-enable = 0x73 (KEYLARGO_GPIO_0 + 0x09)
 *   cpu-interrupt-enable = 0x74 (KEYLARGO_GPIO_0 + 0x0a)
 *   UNI_N_VERSION_10A = 7. */
static const uint8_t REG_UNINORTH[8] = {0xF8,0,0,0, 0x01,0,0,0};
static const uint32_t kCore99GpioSoftResetCpu0   = 0x5bu;
static const uint32_t kCore99GpioTimebaseEnable  = 0x73u;
static const uint32_t kCore99GpioCpuIntEnable    = 0x74u;
static const uint32_t kCore99UniNorthDeviceRev   = 7u;
static const uint8_t PMU_VERSION_KL[4] = {0x00,0xd0,0x74,0x0c};
static const uint8_t KBD_FN_KEYS[4]  = {0xff,0xf0,0x00,0x00};
static const uint8_t BACKLIGHT_REG[4] = {0,0,0xf3,0x00};
static const uint8_t PMU_PRIM_INFO[] = {
	0x00,0x00,0x00,0xff, 0x00,0x00,0x00,0x60, 0x00,0x00,0x3e,0x80,
	0x00,0x01,0x7f,0xb5, 0x02,0x02,0xd6,0x07, 0x00,0x00,0x00,0x00,
	0x00,0x01,0x13,0x00, 0x46,0x00,0x02,0x20, 0x10,0x14,0x00
};
static const uint8_t IRQ_ESCC2[16]   = {0,0,0,0x25, 0,0,0,1,
                                        0,0,0,0x24, 0,0,0,1};              /* level  */
static const uint8_t IRQ_ESCC_A2[8]  = {0,0,0,0x25, 0,0,0,1};              /* level  */
static const uint8_t IRQ_ESCC_B2[8]  = {0,0,0,0x24, 0,0,0,1};              /* level  */
static const uint8_t IRQ_IDE2[16]    = {0,0,0,0x0d, 0,0,0,1,
                                        0,0,0,0x0e, 0,0,0,1};              /* level  */
/* #2524 (NS_M18_ATAPI_DMA on, the default; =0 rolls back): the same pair with the DMA cell edge-sensed, as
 * on real KeyLargo (powerbook6-4 ata-3 interrupts = <0x18 1 0x0c 0>; "only GPIO/DMA
 * sub-channels are sense=0" above). Measured 2026-10-24: with the level cell the
 * 9.2.2 ATA driver programs IVPR[0x0e]=0x00420004 (level) and enables it, so the
 * DBDMA descriptor interrupt -- a one-shot event with no device-side clear --
 * never latched (raises=12 iacks=0) and the driver gave up and ejected the CD.
 * NS_M18_ATAPI_DMA=0 keeps IRQ_IDE2 byte-identical. */
static const uint8_t IRQ_IDE2_DMA_EDGE[16] = {0,0,0,0x0d, 0,0,0,1,
                                             0,0,0,0x0e, 0,0,0,0};          /* level, edge */
static bool ofci_atapi_dma_on(void)
{
	/* Default on (2026-10-24); must agree with dev_ata.cpp atapi_dma_from_env().
	 * Only an explicit "1" or unset is on; "0" and refused values stay level. */
	return MachineAtapiDmaEnabled();
}
static bool ofci_ata_disk_dma_on(void)
{
	/* Shares ATA_DISK_DMA_DEFAULT and parsing with dev_ata.cpp disk_dma_from_env(). */
	return MachineAtaDiskDmaEnabled();
}
static const uint8_t CELL_TWO_IC[4]  = {0,0,0,2};   /* #interrupt-cells = 2 */
static const uint8_t CELL_ZERO_IC[4] = {0,0,0,0};   /* #address-cells   = 0 */
static const uint8_t IRQ_ENET[4]     = {0,0,0,0x1c};
/* interrupt-map-mask matching the {child-src#, parent-phandle, parent-src#} row
 * layout below: only the child source# is the lookup key. */
static const uint8_t IRQMASK_REAL[12] = {0xff,0xff,0xff,0xff, 0,0,0,0, 0,0,0,0};
static const uint8_t REG_ESCC[8]     = {0xF3,0x01,0x20,0, 0,0,0x01,0}; /* (0xF3012000, 0x100) */
static const uint8_t REG_VIACUDA[8]  = {0xF3,0x01,0x60,0, 0,0,0x20,0}; /* (0xF3016000, 0x2000) */
/* #194: the ata-3 taskfile aperture our dev_ata model occupies — ATA_CORE99_BASE /
 * a full mac-io page (dev_ata.h): (0xF3020000, 0x1000).  The @20000 unit-address
 * node was MISSING its `reg` (every sibling has one); without it the Mac ROM ATA
 * Manager cannot locate the IDE taskfile to probe the bus -> GetDevConfig ($AAF1)
 * fails -> the milestone-5 ATADisk load/CSOD event loop never converges. Added so
 * the real ATA Manager finds dev_ata (gated with the device it describes). */
static const uint8_t REG_ATA[8]      = {0xF3,0x02,0,0, 0,0,0x10,0}; /* (0xF3020000, 0x1000) */
/* #194: logical bases consumed by the KeyLargo ATAPluginInit. The real Core99 ata-3
 * node has two reg tuples: taskfile {0x20000,0x1000} and DBDMA {0x8800,0x100}
 * (oracle-corpus/of-devicetree-powerbook6-4-ioreg.txt). Our mac-io aperture is
 * 0xF3000000 and V=P, yielding 0xF3020000 and 0xF3008800. The first is dev_ata;
 * the second currently lands in the honest absent-device mac-io stub (DMA remains
 * unimplemented, while the AIM can still select its PIO probe path).
 * POKE-LEDGER #57: faithful machine-description input from a real-hardware oracle. */
static const uint8_t ATA_ADDRS[8]    = {0xF3,0x02,0,0, 0xF3,0x00,0x88,0};
/* Real PowerBook6,4 KeyLargo ata-3 value (oracle-corpus ioreg line 1344).
 * The 1.2.8 AIM asks NameRegistry for a 20-byte prefix and consumes five cells;
 * retain the complete 32-byte hardware property in the tree. */
static const uint8_t ATA_PIO_TIMING[32] = {
	0x00,0x00,0x05,0x26, 0x00,0x00,0x00,0x85,
	0x00,0x00,0x00,0x25, 0x00,0x00,0x00,0x25,
	0x00,0x00,0x00,0x25, 0x00,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00, 0x00,0x00,0x00,0x00
};
/* #281: AAPL,address = the OF-assigned VIRTUAL base of a device's registers. Our MMIO
 * is V=P (the machine layer maps these 1:1), so each is just its own reg base -- the
 * same convention we already serve on the OpenPIC node (OPENPIC_ADDR above). Derived
 * from OUR MMIO map, not copied from any dump. */
static const uint8_t ESCC_ADDR[4]    = {0xF3,0x01,0x20,0}; /* 0xF3012000 */
static const uint8_t VIACUDA_ADDR[4] = {0xF3,0x01,0x60,0}; /* 0xF3016000 */
static const uint8_t MACIO_ADDR[4]   = {0xF3,0,0,0};       /* 0xF3000000 = REG_MACIO base */
static const uint8_t CELL_ONE[4]     = {0,0,0,1};
static const uint8_t CELL_TWO[4]     = {0,0,0,2};
static const uint8_t CELL_THREE[4]   = {0,0,0,3};
static const uint8_t CELL_ZERO[4]    = {0,0,0,0};
static const uint8_t CLOCK_FREQ_100MHZ[4] = {0x05,0xf5,0xe1,0x00}; /* 100 MHz, BE */
#define CELL_ZERO_PLACEHOLDER() (CELL_ZERO)

/* #328 PCI scan substrate, Package 2 (NS_M18_PCI_SCAN, shared with the
 * dev_pci_config.cpp MMIO half of this substrate -- see main_unix.cpp).
 *
 * bus-range = <0 0>: a single-bus host bridge, exactly the value MEASURED on
 * every real pci@f2000000-class node in the oracle corpus (tools/oracle-
 * corpus/of-devicetree-powerbook6-4-ioreg.txt lines 547/764/1549 -- all
 * <0000000000000000>). */
static const uint8_t BUS_RANGE_0_0[8] = {0,0,0,0, 0,0,0,0};

/* ranges: the oracle's 48-byte TWO-WINDOW shape, mirrored from a REAL
 * pci@f2000000 host bridge (of-devicetree-powerbook6-4-ioreg.txt:784,
 * decoded byte-for-byte below) with its machine-specific third (16MB
 * AGP-slot memory) window dropped -- that window's parent base (0xf3000000)
 * is a DIFFERENT bridge's own aperture on that real machine, not a generic
 * PCI-host property, so it is not ours to mirror. The two GENERIC windows
 * every PCI-Family host bridge needs are kept verbatim:
 *   - I/O space:     child (0x01000000,0,0)          -> parent 0xf2000000, size 0x00800000
 *   - 32-bit memory: child (0x02000000,0,0x80000000) -> parent 0x80000000, size 0x10000000
 * Each entry is (#address-cells=3 child-addr, 1 parent-addr cell, #size-cells=2
 * size) = 6 words = 24 bytes; two entries = 48 bytes, matching the spec's
 * "48B two-window shape" exactly. Notably the I/O window's parent base+size
 * (0xf2000000 + 0x800000) is precisely where our new int-ack aperture begins
 * (dev_pci_config.h) -- corroborating, not coincidental: the real bridge's
 * own I/O space ends exactly where its special-cycle/int-ack region starts. */
static const uint8_t RANGES_PCI_2WIN[48] = {
	0x01,0,0,0,  0,0,0,0,  0,0,0,0,    0xF2,0,0,0, 0,0,0,0, 0,0x80,0,0,
	0x02,0,0,0,  0,0,0,0,  0x80,0,0,0, 0x80,0,0,0, 0,0,0,0, 0x10,0,0,0,
};

/* #331 default-off AGP-topology discriminator.  A real PowerBook6,4 proves
 * that UniNorth exposes a separate /pci@f0000000 nexus with a
 * uni-north-agp@b function, but its NVDA resource windows are not values for
 * NewSheep's ATI model.  These translations are instead derived from the
 * resources NewSheep exposes: the authentic 256-byte BAR1 PCI-I/O alias fits
 * within the standard 8 MiB UniNorth I/O window, while the memory rows cover
 * the complete 64 MiB ATI BAR0 family and 16 KiB BAR2 register/census surface.
 * Memory child and parent addresses are identical because those mappings are
 * V=P.  Each standard PCI range is 3 child-address cells + 1 root-address cell
 * + 2 size cells.  QEMU's UniNorth model supplies the slot/pin swizzle used
 * below; this table makes no claim about a PowerBook ATI assignment. */
static const uint8_t RANGES_PCI_AGP_ATI[72] = {
	0x01,0,0,0, 0,0,0,0, 0,0,0,0, 0xF0,0,0,0, 0,0,0,0, 0,0x80,0,0,
	0x02,0,0,0, 0,0,0,0, 0x80,0,0,0, 0x80,0,0,0, 0,0,0,0, 0x04,0,0,0,
	0x02,0,0,0, 0,0,0,0, 0x88,0,0,0, 0x88,0,0,0, 0,0,0,0, 0,0,0x40,0,
};

/* S-B.1 (#101 disk lane #183): the OF-CI boot-device provision. Default-OFF; ON
 * gives HEAVY a real /chosen bootpath + a boot-volume block node (disk@1 under the
 * ata node) so the guest Start Manager's OF-CI device-open resolves to a node whose
 * read-blocks lands in disk_backend (trampoline_ofci_backends.cpp). This is the
 * FAITHFUL bootstrap surface (recon: 2026-07-04-sb-bootstrap-reach.md) — the guest
 * loads its own first System bytes from OF-served host sectors; the DQE/DCE/System/
 * [0x1da4] RD stay guest-produced (never poked). Serving the bytes still requires
 * NS_M18_DISK_SERVE (disk_backend read-blocks); this flag only exposes the device.
 * Gate-OFF is byte-identical (bootpath stays the zero placeholder, no disk@1 node) —
 * only the getenv read is added. */
static int disk_bootdev_on(void)
{
	static int cached = -1;
	if (cached < 0) {
		cached = MachineDiskBootdevEnabled() ? 1 : 0;
	}
	return cached;
}

/* #2847 option (ii) follow-up: the boot-time .Disk HLE's StartLib identity (default OFF).
 * True only when NS_II_BOOT_DISK_HLE is armed on the NewWorld profile (the same
 * predicate as rom_patches.cpp NsIiBootDiskHleArmed) AND NS_II_BOOT_DISK_STARTLIB is not
 * an off value.  The sub-switch defaults ON inside the gate and exists so one binary can
 * run the without-fix control arm (NS_II_BOOT_DISK_STARTLIB=0 reproduces #2849 exactly).
 * WHY it lives here and not in rom_patches.cpp: this OF-CI builder and the .Disk seam
 * must agree on one answer, and the machine layer may not call into rom_patches.cpp.
 * Gate unset: false, so the product tree and bootpath are byte-identical. */
bool of_ci_ii_boot_disk_startlib_on(void)
{
	static int cached = -1;
	if (cached < 0)
		cached = (MachineEnvFlag("NS_II_BOOT_DISK_HLE") && MachineProfileIsNewWorld() &&
		          MachineIiBootDiskStartlibEnabled()) ? 1 : 0;
	return cached;
}

/* The /chosen bootpath that names the .Disk HLE's node (below, under mac-io).  Form
 * "<path>/<terminal>@0:N", as GETSTARTUPDEVICE-BOOTPATH.md requires: the ':' switches
 * StartLib's @unit parser on, and '@0' matches the {0,0} device address StartLib derives
 * for an 'ata ' interface.  ':0' is never compared, because .Disk answers 'ofpt'
 * "not partitioned" and StartLib then takes its lenient branch. */
static const char II_HLE_DISK_BOOTPATH[] = "/pci/mac-io/disk@0:0";

/* PR #211 / issue #194 -- OF-CI /cpus/PowerPC,G4@0 value fidelity gate.
 *
 * WHY: the OF-CI value-fidelity audit (2026-07-09, NS_OFCI_TRACE HEAVY boot)
 * measured the HEAVY ROM getprop'ing a dozen standard CPU-node properties off
 * /cpus/PowerPC,G4@0 and receiving NOT-FOUND (len=-1) for every one but `reg`:
 * clock-frequency, bus-frequency, timebase-frequency, cpu-version, i/d-cache-
 * size/-sets/-block-size/-line-size, tlb-size/-sets, reservation-granule-size.
 * A real Open Firmware /cpus node always carries all of these; their absence is
 * a genuine device-tree fidelity gap (impacts timing calibration -- Microseconds/
 * DelayFor derive from timebase-frequency -- and Gestalt CPU/cache reporting).
 *
 * WHY DEFAULT-ON: these are correct, machine-consistent values for the CPU we
 * actually emulate; a faithful /cpus node is simply more correct than a bare one.
 * The opt-out exists purely for A/B measurement in case some downstream ROM path
 * behaves differently once the properties resolve (my timing hypothesis).
 * Gate-OFF is byte-identical to the historical tree (only the getenv read added). */
static int ofci_cpu_props_on(void)
{
	static int cached = -1;
	if (cached < 0) {
		/* default ON: only an explicit "0" disables it. */
		cached = MachineFrontierGate("NS_M18_OFCI_CPU_PROPS") ? 1 : 0;
	}
	return cached;
}

/* ---- OF-CI root model/compatible machine-identity fidelity gate (PR #211, #212, #194) ----
 *
 * WHY: on authentic Apple hardware the device-tree root `model` is the MACHINE-ID
 * string (the gold PowerBook5,6 dump has model="PowerBook5,6") and `compatible` is a
 * NULL-separated list "<machine-id>\0<platform-family>\0Power Macintosh\0"
 * (gold = "PowerBook5,6\0MacRISC3\0Power Macintosh\0"). We historically served
 * model="Power Macintosh" (which is really only the GENERIC LAST entry of that list)
 * and compatible="MacRISC" (single token, not the list). The ROM getprops both at the
 * root (ph=1) with getproplen/nextprop and copies them into the Name Registry, so the
 * OS reads them as machine identity. Our target machine is PowerMac3,1 ("Sawtooth" G4
 * AGP) -> faithful values are model="PowerMac3,1" and the list below.
 *
 * DEFAULT-ON (flipped 2026-07-09 after the A/B measurement below cleared it). This is
 * BEHAVIOR-AFFECTING machine identity (the OS copies root model/compatible into the Name
 * Registry), so it was first shipped default-OFF for a deliberate A/B HEAVY measurement:
 * gate-on vs gate-off produced a BYTE-IDENTICAL park (same 0x50035fbe accl park,
 * program_max=8, dr68k=1, irq_fired=2) -- no regression, no #201 movement (as expected;
 * #201 is a heap/FontMgr issue). With no downside measured and the value strictly more
 * faithful, I flipped it ON. Opt-out `NS_M18_OFCI_MACHINE_ID=0` preserved for A/B. It
 * does NOT target #201 -- purely OF/machine-identity fidelity.
 *
 * WHY THE LIST IS "PowerMac3,1\0MacRISC2\0MacRISC\0Power Macintosh" (CONFIRMED, #213,
 * 2026-07-11): a genuine PowerMac3,1 (Mac OS X 10.2.5, via Magnicomp SysInfo's IOKit/
 * ioreg-derived report, oracle-corpus/of-devicetree-powermac31-sysinfo.json) reports
 * `Compatible: PowerMac3,1, MacRISC2, MacRISC, Power Macintosh` -- FOUR tokens, not
 * the three we previously served ("PowerMac3,1\0MacRISC\0Power Macintosh", missing
 * "MacRISC2"). Sawtooth is Core99-gen1 (UniNorth 1.0.x) and matches BOTH the "MacRISC2"
 * and "MacRISC" platform-family generations on real hardware (Apple's compatible lists
 * are cumulative -- a machine lists every family it's compatible with, broadest last).
 *
 * ALTERNATIVES: (a) fold under NS_M18_OFCI_CPU_PROPS -- rejected: that gate is default-ON
 * and names /cpus values; this is a distinct, riskier, default-OFF concern. (b) forge a
 * value we're unsure of -- rejected (leave-out-over-forge); this list is now real-hardware
 * sourced, not a guess. */
static int ofci_machine_id_props_on(void)
{
	static int cached = -1;
	if (cached < 0) {
		/* default ON (flipped 2026-07-09, A/B-cleared): only explicit "0" disables. */
		cached = MachineFrontierGate("NS_M18_OFCI_MACHINE_ID") ? 1 : 0;
	}
	return cached;
}

/* ---- OF-CI mac-io #address-cells/#size-cells fidelity gate (PR #211, #212, #194) ----
 *
 * WHY: the `make of-audit` differential (tools/of-diff.py vs the real-Apple +
 * OpenBIOS device-tree corpus) flagged TWO HIGH-impact COMPLETENESS gaps — the ROM's
 * device-tree walker getprops `/pci@f2000000/mac-io@c` for `#address-cells` AND
 * `#size-cells` 4x each and we returned NOT-FOUND. The walker needs a node's cell
 * counts to parse the `reg` tuples of that node's CHILDREN before it can descend into
 * them; on mac-io that is escc@12000 / via-cuda@16000 / ata-3@20000 / interrupt-
 * controller@40000. Without the cells the walker cannot cleanly interpret the child
 * unit addresses (same failure class the root #size-cells gap caused — see the root
 * node's #size-cells note below).
 *
 * WHY THESE VALUES (1 / 1): mac-io is a standard IEEE-1275 single-cell node. The real
 * Apple dump (oracle-corpus/of-devicetree-realmac.json) and the OpenBIOS dump both
 * carry the device-tree ROOT as #address-cells=1 / #size-cells=1, and every mac-io
 * child we emit encodes `reg` as exactly 8 bytes = <1 address cell, 1 size cell>
 * (REG_ESCC / REG_VIACUDA above). So 1/1 is the ONLY value consistent with our own
 * child reg encoding. (The real-Apple corpus capture is partial — 3 nodes, no mac-io
 * subtree — so the authoritative source for the mac-io VALUE is the IEEE-1275 mac-io
 * binding + our child-reg-cell count, cross-checked against the root node's cells.)
 *
 * ALTERNATIVES considered: (a) reuse NS_M18_OFCI_CPU_PROPS — rejected: that gate names
 * the /cpus fidelity change; folding an unrelated mac-io fix under it muddies A/B
 * measurement. (b) unconditional — rejected: keep the same opt-out discipline as the
 * CPU-props change so a downstream ROM-path A/B stays possible (my timing hypothesis).
 * (c) re-encode child reg as mac-io-RELATIVE single-cell offsets to match real Apple
 * exactly — deferred: our reg blobs are ABSOLUTE (0xF3xxxxxx) by our deliberate MMIO
 * layout; the CELL COUNT (1/1) is identical either way, so the walker parses correctly.
 *
 * BLOCKERS / scope: NewWorld-only in practice — of_ci_create_core99() is only invoked
 * on the NS_M18/NewWorld trampoline paths (sheepshaver_glue.cpp, MachineProfileIsNewWorld
 * gate), so OldWorld boots never build this tree. Gate-OFF is byte-identical to the
 * historical tree except the two absent props. Default ON: a more-faithful mac-io node
 * is simply more correct. This is a fidelity fix, NOT a #201/#194 park fix — expect the
 * boot to still park identically at the accl wall (#201, #194-gated). */
static int ofci_macio_cells_on(void)
{
	static int cached = -1;
	if (cached < 0) {
		/* default ON: only an explicit "0" disables it. */
		cached = MachineFrontierGate("NS_M18_OFCI_MACIO_CELLS") ? 1 : 0;
	}
	return cached;
}

/* ---- #281/#212: the ADB bus + its /aliases entries (NS_M18_OFCI_ADB, default-ON NewWorld) ----
 *
 * WHY: this is the measured #281 starvation. The Trampoline's machine-description
 * builder (MacOS.elf fn 0x00206358, runs in the interpreter during NK cold-init)
 * derives the ProductInfo feature words by PROBING OUR OF-CI device tree: each
 * capability bit is set ONLY if the corresponding property/device is FOUND. Our tree
 * has no ADB bus and an /aliases node carrying nothing but `name`, so the probes miss,
 * the builder faithfully emits a capability-CLEAR record, and ExtValid1 bit 58 -- the
 * pre-USB keyboard/ADB callback capability -- stays clear. That is what skips the
 * keyboard/ADB callback, leaves ExpandMem+0x294 NULL, and ends in CallUniversalProc(0)
 * -> resume-to-0 -> dsChkErr=5 -> the 0x500047ae park. The builder is a faithful
 * emitter that is INPUT-STARVED, not buggy -- so the fix belongs here, in our OF, not
 * in a forged ExtValid word.
 *
 * MEASURED (live HEAVY demand log, NS_OFCI_TRACE=buf, this branch): the walker probes
 *   getproplen(/aliases,'keyboard') -> len=-1 NOT-FOUND   (x2)
 *   getproplen(/aliases,'screen')   -> len=-1 NOT-FOUND   (x2)
 * and with part-1 + part-2a in place the record's ExtValid1 measures 0x00048861 vs the
 * known-good 0x0784886f -- a residual of exactly 0x0780000e, which is the single
 * builder case gated on a device-handle global that stays NULL.
 *
 * WHY THESE VALUES (derived from the hardware WE model -- never copied from QEMU):
 * our machine layer really does implement an ADB bus behind the Cuda
 * (machine/adb_stub.cpp, the Cuda's ADB packet path; shared/adb.cpp for host input).
 * adb_stub.cpp's reset defaults ARE the bus we emulate:
 *     keyboard: devaddr 2, handler 1 (Apple Standard Keyboard)
 *     mouse:    devaddr 3, handler 2 (Classic 200 cpi)
 * so the `reg` cells below (2 and 3) are that device's ACTUAL bus address in our
 * machine, and the nodes describe input hardware we genuinely present to the guest.
 * This is the "author OUR OF faithfully" line, not a forge: we are not fabricating a
 * capability, we are DESCRIBING one we implement but had failed to publish. (A real
 * PowerMac3,1 Sawtooth shipped a USB keyboard; we do not emulate USB, we emulate ADB,
 * so ADB is the faithful description of THIS machine. Bit 58 is literally the "pre-USB
 * ADB keyboard" capability -- true of us, false of a stock Sawtooth. Deriving from our
 * own device set is exactly what the charter demands; copying Sawtooth's USB shape here
 * would be the unfaithful move.)
 *
 * The /aliases values are real, RESOLVING paths into the nodes created below -- a
 * dangling alias string would be a forge (it would answer the probe while naming a
 * device that does not exist). `screen` resolves to our existing /display node.
 *
 * ALTERNATIVES considered: (a) forge ExtValid1 = 0x0784886f (the QEMU word) -- REJECTED,
 * that is the exact forge the charter forbids, and it would lie about the machine.
 * (b) publish only the /aliases strings without the nodes -- REJECTED as a dangling-alias
 * forge (see above). (c) fold into NS_M18_OFCI_COMPAT -- rejected: that gate names the
 * `compatible`-carrier change; a separate gate keeps the #281 A/B clean.
 *
 * PROMOTED to DEFAULT-ON for NewWorld (s399 VALIDATED, s401 flip). The A/B is banked:
 * publishing this ADB node feeds the HardwareInit ProductInfo-merge the via-cuda ADB
 * child it probes for, so the merge derives the ADB-transport byte $dd4 (68k low-mem
 * 0xdd4) as Cuda 0x06 instead of the "no ADB bus" fallback 0x0a. StartBoot's predicate
 * 0x50001132 then PASSES ((0x06 & 0x0e) == 6 == Cuda) and runs the Cuda-driver one-time
 * init 0x50009bb0, advancing the heavy-frontier off the 0x50009c9c Cuda-poll wedge into
 * deep 68k System-RAM init (hwm 3612 -> 6110). ORTHOGONAL to the 0x500047ae baseline park
 * (s400 MEASURED: heavy-baseline + this gate still parks at 0x500047b0 -- the 4 frontier
 * gates clear that park, not OFCI_ADB), so the flip does not disturb heavy-baseline.
 * Gate-off (NS_M18_OFCI_ADB=0, or any non-NewWorld profile) is byte-identical to the
 * historical tree. POKE-LEDGER row 49: FAITHFUL producer-input (a real device we model,
 * described in our OF), NOT a poke -- nothing here writes guest memory or fabricates an
 * output value. Force off with NS_M18_OFCI_ADB=0. */
static int ofci_adb_on(void)
{
	static int cached = -1;
	if (cached < 0)
		cached = MachineFrontierGate("NS_M18_OFCI_ADB") ? 1 : 0;
	return cached;
}

/* ---- #281/#212: the /display framebuffer properties (NS_M18_OFCI_DISPLAY, default-OFF) ----
 *
 * WHY: our /display node publishes only name/device_type/display-type/screen -- no
 * `address`, no geometry. A real OF display node carries the framebuffer base plus
 * width/height/depth/linebytes, and the Trampoline probes them. The live demand log
 * MEASURES the consequence: it resolves /aliases screen -> /display, getprops
 * 'address' -> NOT-FOUND, and then calls open('') which returns ih=0 -- a NULL device
 * handle. The builder has a case gated on a device-handle global that is NULL, whose
 * skip is the last unexplained ExtValid1 residual (0x0780000e, containing bit 58); a
 * failed display open is the only NULL handle actually visible in the trace, so this
 * is the leading (SUSPECTED, not proven) candidate for it.
 *
 * WHY THESE VALUES (all DERIVED from the video we actually present -- nothing invented):
 *   address   = screen_base   (video.cpp: the guest-visible frame buffer base; the exact
 *                              value our own video driver reports to the guest as
 *                              saveBaseAddr, and that gfxaccel.cpp compares against)
 *   width/height/linebytes/depth = VModes[cur_mode] (viXsize / viYsize / viRowBytes /
 *                              viAppleMode) -- the mode we are actually displaying.
 * depth is published in BITS (1/2/4/8/16/32), the IEEE-1275 unit, decoded from the
 * Apple mode code rather than assumed.
 *
 * HONESTY GUARD: if screen_base is 0 (video not yet up when the tree is built) we
 * publish NOTHING and say so on stderr. Publishing address=0 would be a lie -- it would
 * answer the probe while naming a framebuffer that does not exist, which is precisely
 * the dangling-value forge this whole effort exists to avoid. An honest NOT-FOUND beats
 * a wrong value.
 *
 * The coherent native device is default-ON for NewWorld after #336 acceptance;
 * NS_M18_DISPLAY_DEVICE=0 retains the legacy recovery A/B. POKE-LEDGER: FAITHFUL
 * producer-input (describes real emulator state in our own OF); writes no guest
 * memory, fabricates no output value. */
static int ofci_display_on(void)
{
	static int cached = -1;
	if (cached < 0) {
		cached = (MachineOfciDisplayEnabled() ||
		          MachineNativeDisplayEnabled()) ? 1 : 0;
	}
	return cached;
}

/* #336: one coherent, config-visible display function.  This is deliberately
 * separate from #328's property-only candidate gates: an OF node without the
 * PCI function, BARs, native driver, and interrupt source behind it is not a
 * device model. The full select/open/VBL/scanout/shutdown acceptance passed in
 * #336, so this now follows the reviewed NewWorld-default frontier-gate policy;
 * explicit =0 remains the recovery A/B. */
static int ofci_display_device_on(void)
{
	static int cached = -1;
	if (cached < 0)
		cached = MachineNativeDisplayEnabled() ? 1 : 0;
	return cached;
}

/* #328's property-only PCI-position experiment remains independently
 * reproducible. #336's complete device gate implies it because the
 * authoritative endpoint is an ordinary child of the one PCI bridge this
 * machine models. Gate-off retains the historical root-level /display node. */
static int ofci_display_pci_on(void)
{
	static int cached = -1;
	if (cached < 0) cached = ofci_display_device_on() ||
	                         MachineDisplayPciEnabled();
	return cached;
}

/* ---- #328 PCI scan substrate, Package 2: pci@f2000000 bridge identity (NS_M18_PCI_SCAN) ----
 *
 * WHY: the funnel disasm (dev_pci_config.h) proved the guest's PCI-Family bus
 * scan computes CONFIG_ADDR/CONFIG_DATA/int-ack from a bus BASE it must read
 * from somewhere -- and a real PCI-Family bus-enumeration pass validates the
 * host bridge's own identity/aperture properties (bus-range, ranges,
 * #address-cells/#size-cells, class-code/vendor-id/device-id) before or
 * while it walks the bus. Today our pci@f2000000 node ships none of those:
 * #address-cells=2 with no #size-cells at all, no bus-range, no ranges, no
 * PCI identity cells -- a scan that checks any of them before proceeding
 * would see an incoherent/incomplete bridge and could bail before ever
 * touching CONFIG_ADDR, which would make dev_pci_config.cpp's new MMIO
 * region set necessary-but-not-sufficient. This is the other half of the
 * substrate: give the BRIDGE NODE ITSELF a coherent, oracle-grounded
 * identity so a scan that checks it has something real to find.
 *
 * #address-cells 2->3 (the riskiest edit here, per spec -- documented, not
 * silently flipped): every real Power Mac /pci@f2000000 in the oracle corpus
 * (of-devicetree-powerbook6-4-ioreg.txt:782, of-devicetree-powermac31-
 * ofctl.json) reports #address-cells=3 -- the standard IEEE1275 PCI
 * phys.hi/mid/lo triplet -- and the 48-byte two-window `ranges` shape this
 * gate publishes is ONLY well-formed under a 3-cell child address (6 words/
 * entry: 3 addr + 1 parent-addr + 2 size = 24B; 2 entries = 48B). Risk: our
 * EXISTING children were built assuming #address-cells=2 (mac-io@c's `reg`
 * is REG_MACIO, a bare 8-byte base+size pair -- 2 cells, not the 5-cell PCI
 * phys.hi/mid/lo+size shape #address-cells=3 implies). Flipping this value
 * makes mac-io@c's reg newly INCONSISTENT with its parent's declared
 * addressing width. Three things de-risk shipping it anyway: (1) that
 * inconsistency already existed in the OTHER direction before this change --
 * #address-cells was 2 but #size-cells was UNSET (IEEE1275 default 1), so
 * mac-io@c's 8-byte reg was already wrong for a strict (2-addr,1-size)=12B
 * read; a full boot to Finder desktop has been observed under that
 * pre-existing mismatch, so nothing in our own OF-CI/guest boot path does
 * generic address-cells-driven reg arithmetic on this node's children today
 * -- lookups are by name/unit-address string match, not IEEE1275 numeric
 * decode. (2) display@10's `reg`/`assigned-addresses` (v5, node_add_cellsN
 * 5-cell calls above) were ALREADY authored in the 3-cell PCI shape,
 * anticipating this exact flip -- so #address-cells=3 makes THAT child MORE
 * consistent, not less. (3) mac-io@c's reg re-encoding is explicitly
 * deferred to the display-function/config-header/BAR work this substrate
 * exists to unblock, not this task -- left unchanged and flagged here.
 * A/B path if this turns out to matter: gate mac-io@c's reg format on this
 * same flag and re-encode it to the 5-cell PCI form; not done pre-emptively
 * because no observed consumer needs it yet.
 *
 * class-code=0x00060000 (bridge, subclass 00 = host bridge -- PCI class-code
 * convention, matching the oracle's own uni-north-agp@B bridge class-code at
 * of-devicetree-powerbook6-4-ioreg.txt:580) + vendor-id=0x106b (Apple) +
 * device-id=0x1f: the literal identity values this task specifies for the
 * UniNorth PCI-1 host-bridge function.
 *
 * Gated by NS_M18_PCI_SCAN -- the SAME gate as dev_pci_config.cpp's MMIO
 * regions (main_unix.cpp), landed together as one substrate. Gate-off keeps
 * every property on this node exactly as before this change (byte-identical
 * default boot; #address-cells stays 2, no bus-range/ranges/class-code/
 * vendor-id/device-id/#size-cells). */
/* #2670 B2: the Apple GMAC PCI function (NS_NW_GMAC, default OFF).
 * Same one-gate rule as the USB node below: the OF node, the PCI config function
 * and the dev_gmac BAR registered in main_unix.cpp live or die together, so the
 * ROM's gmac lanLib is never pointed at registers nobody backs. main_unix adds
 * MachineProfileIsNewWorld() to the same MachineEnvFlag; this tree is built only
 * on NewWorld (see the of_ci_create_core99 note below), so the two agree. */
static uint8_t *ethernet_pci_image;
static uint32_t ethernet_pci_size;

enum of_ethernet_driver of_ci_ethernet_driver(void)
{
	// Decide once, before attaching RX. OF publishes those same bytes even if
	// the external file changes between backend attachment and tree creation.
	static const auto driver = [] {
		if (!MachineProfileIsNewWorld() || !MachineEnvFlag(GMAC_ENV_GATE) ||
		    !MachineEnvFlag("NS_2853_ETHER_NDRV"))
			return OF_ETHER_GMAC;
		if (!MachineEnvFlag("NS_2853_PCI_PEF"))
			return OF_ETHER_BUILTIN; // Historical full-driver research arms.
		if (MachineEnvFlag("NS_2853_GUEST_IMPORTS") &&
		    load_experimental_pef("NS_2853_PCI_PEF", "ETHER-NDRV", &ethernet_pci_image, &ethernet_pci_size))
			return OF_ETHER_PCI;
		fprintf(stderr, "[ETHER-NDRV] PCI driver unavailable; using Apple GMAC\n");
		return OF_ETHER_GMAC;
	}();
	return driver;
}

bool of_ci_ethernet_guest_imports(void)
{
	static const bool enabled = of_ci_ethernet_driver() != OF_ETHER_GMAC &&
	                            MachineEnvFlag("NS_2853_GUEST_IMPORTS");
	return enabled;
}

static void publish_trial_ethernet_driver(struct of_node *gm)
{
	node_add_str(gm, "compatible", "sheepstation,ethernet");
	node_add_str(gm, "AAPL,connector", "ethernet");
	if (of_ci_ethernet_driver() == OF_ETHER_PCI) {
		node_add_prop(gm, "driver,AAPL,MacOS,PowerPC", ethernet_pci_image, ethernet_pci_size, false);
		fprintf(stderr, "[ETHER-NDRV] published PCI experiment bytes=%u\n", ethernet_pci_size);
		return;
	}
	static uint8_t pef[] = {
#include "../EthernetDriverFull.i"
	};
	static_assert(sizeof(pef) == ETHER_NDRV_FULL_PEF_SIZE, "revalidate the Ethernet PEF offsets");
	if (!ether_ndrv_patch_pef(pef, sizeof(pef), MachineEnvFlag("NS_2853_GUEST_IMPORTS")))
		return;
	node_add_prop(gm, "driver,AAPL,MacOS,PowerPC", pef, sizeof(pef), false);
	fprintf(stderr, "[ETHER-NDRV] published ot-driver bytes=%zu node=ethernet@d\n", sizeof(pef));
}

static int ofci_gmac_on(void)
{
	static int cached = -1;
	if (cached < 0)
		cached = MachineEnvFlag(GMAC_ENV_GATE) ? 1 : 0;
	return cached;
}

static int ofci_pci_scan_on(void)
{
	static int cached = -1;
	if (cached < 0) cached = ofci_display_device_on() ||
	                         MachineFrontierGate("NS_M18_DEV_USB") ||
	                         ofci_gmac_on() ||
	                         MachinePciScanEnabled();
	return cached;
}

/* ---- #281: the USB node (NS_M18_DEV_USB) -- describes the OHCI we now MODEL ----
 *
 * This node is published ONLY when the OHCI device model is actually on the bus
 * (machine/dev_usb_ohci.cpp, same NS_M18_DEV_USB gate, registered in main_unix.cpp at
 * USB_OHCI_CORE99_BASE). One gate for both halves, deliberately: an OF node without the
 * device behind it is a LIE about the machine -- that was the earlier
 * NS_M18_OFCI_USB_PROBE diagnostic, now retired and replaced by this. The node and the
 * hardware live or die together.
 *
 * WHAT THE DISASSEMBLY PROVES (MacOS.elf, offline disasm -- see the #281 Task-0):
 *   - HandleSpecialNode @0x0020751c dispatches on a case index via a jump table @0x00102eb0.
 *   - Case 19 @0x00207c74:  lwz r3,0(r30); oris r3,r3,0x400; stw r3,0(r30)
 *     i.e. ExtValid1 |= 0x04000000 -- **bit 58**. (r30 = r2+0x2c9c = 0x00102e84, the
 *     ExtValid1 accumulator.)
 *   - The caller's node-match table (ptr @[r2-0x114] = 0x00103e60, 0x20-byte entries,
 *     case index at +0x10) gives case 19 = { name='usb', device_type='usb' }.
 *   ⇒ **bit 58 is the USB-PRESENT capability, not an ADB/keyboard one.**
 * Cross-checks that confirm the decode: case 7 = {name='adb', device_type='adb'} is the
 * one our new ADB bus hits (it produced ExtValid0's 0x6); case 20 = {name='keyboard'} is
 * gated on AAPL,has-embedded-fn-keys and sets 0x08000000 -- absent for our desktop
 * keyboard AND absent on QEMU (0x0784886f has no 0x08000000), exactly as it should be.
 *
 * WHY THIS MATTERS: every NewWorld Mac is a USB machine -- there is no ADB-only NewWorld
 * model -- so this ROM installs the ExpandMem+0x294 callback ONLY when it sees USB, then
 * calls it unconditionally. A machine with NO USB therefore takes CallUniversalProc(0) ->
 * dsChkErr=5 -> the 0x500047ae park. And the Core99 / PowerMac3,1 we CLAIM to be really
 * does have an OHCI in its KeyLargo -- so our no-USB state was the UNFAITHFUL one, and
 * modelling the controller is the faithful fix.
 *
 * VALUES: `reg` is the aperture our own device model occupies (USB_OHCI_CORE99_BASE,
 * dev_usb_ohci.h -- OURS, not a QEMU/real BAR; same Rule-0 caveat as dev_ata).
 * `compatible = "pciclass,0c0310"` is the generic Open Firmware identity used by the
 * ROM's OHCI native driver (`TheDriverDescription.nameInfoStr` has the same value).
 * This is also the class-compatible string present on the real USB-OHCI nodes in our
 * device-tree oracle; "ohci" alone is not a DriverLoader identity. The separately
 * selectable HID mouse now occupies port 1 after native USB-family startup;
 * NS_M18_USB_HID_MOUSE=0 retains an honest empty-root-hub arm.
 *
 * POKE-LEDGER: FAITHFUL device model + its honest OF description. Not a poke: it writes
 * no guest memory, forges no ExtValid word, and invents no device on the bus. */
static int ofci_usb_on(void)
{
	static int cached = -1;
	if (cached < 0)
		cached = MachineFrontierGate("NS_M18_DEV_USB") ? 1 : 0;
	return cached;
}

/* Bits-per-pixel for an Apple viAppleMode depth code (video.h APPLE_*_BIT). */
static uint32_t ofci_bpp_for_apple_mode(uint32 apple_mode)
{
	switch (apple_mode) {
	case APPLE_1_BIT:  return 1;
	case APPLE_2_BIT:  return 2;
	case APPLE_4_BIT:  return 4;
	case APPLE_8_BIT:  return 8;
	case APPLE_16_BIT: return 16;
	case APPLE_32_BIT: return 32;
	default:           return 0;   /* unknown -> caller publishes nothing */
	}
}

/* ---- #212/#235 Track-2 fidelity fix: faithful per-node `compatible` on Core99 carriers ----
 * Gate NS_M18_OFCI_COMPAT — DEFAULT-ON since 2026-07-12 (opt-out: NS_M18_OFCI_COMPAT=0).
 * NewWorld-only. Issues #212 (OF-CI value fidelity), #194 (disk). NOT a #201 fix — #201
 * (accl park 0x50035fd0) closed via the unrelated #80 NS_M18_HEAP_INIT patch (PR
 * #251/#252); the mechanism below was the leading #201 hypothesis before that landed and
 * is kept here as the (accurate, cross-machine-confirmed) fidelity rationale for shipping
 * these two `compatible` strings by default — see docs/newworld-boot/OF-CI-FIDELITY.md.
 *
 * MECHANISM (this was the leading #201 hypothesis, 2026-07-11 — since superseded as the
 * #201 root but the matcher behavior itself is real and unaffected by that correction):
 *   The Trampoline's ROM prop-parcel matcher reads device_type/compatible via OF-CI
 *   getprop against OUR device tree (NOT the ROM's PMR&BGsTree node data — that was a
 *   red herring; see 2026-07-11-parcel-matcher-blob-grep-findings.md §Interpretation).
 *   Parcelfile match rule (flag 0x0000c = 0x8|0x4): a `prop` parcel attaches to a DT
 *   node iff (device_type == b) AND (compatible contains a). When a carrier node lacks
 *   `compatible`, the flag-0xc parcels for it match NOTHING, so its code fragments
 *   (pef,AAPL,MacOS,PowerPC,{prepare,register} for the prepare libs; driver,AAPL,MacOS,
 *   PowerPC / lanLib,AAPL,MacOS,PowerPC for device drivers) never attach -> the 68k
 *   PREPARE-search helper 0x500014e0 returns empty -> no bulk CFM PREPARE cascade ->
 *   SysZone stays 86 KB -> #201 accl park. The oracle confirms this class of property
 *   IS authored on a real 9.0.1 boot (2026-07-11-pef-property-oracle-confirm.md), so
 *   HEAVY's empty search is a genuine divergence, OF-fidelity-immune (ROM-resident data).
 *
 * WHAT THIS PROVISIONS (the FULL Core99-present carrier set, extending the pilot's 2):
 *   node          | device_type | compatible     | gate            | Parcelfile line / payload
 *   --------------|-------------|----------------|-----------------|------------------------------
 *   /pci@f2000000 | pci         | "uni-north"    | NS_M18_OFCI_COMPAT | L150: pef,...,prepare (UniNorth_PCICyclesLib)
 *   via-cuda@16000| via-cuda    | "cuda"         | NS_M18_OFCI_COMPAT | L95:  pef,...,register (via-cuda PowerMgrPlugin)
 *   ethernet      | network     | "gmac"         | ..._COMPAT_DRIVERS | L100: lanLib,AAPL,MacOS,PowerPC (gmac_lanLib)
 *   ata-3@20000   | ata         | "keylargo-ata" | ..._COMPAT_DRIVERS | L114: driver,AAPL,MacOS,PowerPC (keylargo-ata)
 *   (nvram already matches Parcelfile L117 flag-0xa by PARENT name==mac-io — no compat.)
 * The 2 pef,prepare/register carriers (uni-north, cuda) are dump-confirmed FIDELITY carriers
 * and are SAFE (park unchanged).  [2026-07-24 correction: these were long described as "the
 * #201 cascade lever".  That causal claim is DISPROVEN -- #201 closed via the unrelated
 * #80 NS_M18_HEAP_INIT patch (PR #251/#252), not OF-CI/Parcelfile matching, and #235's own
 * Task-0 measured 92 NameRegistry demands with 0 NOT-FOUND.  Keep them for fidelity only.] the 2 driver-family carriers (gmac, keylargo-ata) sit behind the
 * separate default-OFF NS_M18_OFCI_COMPAT_DRIVERS sub-gate because matching them fires an
 * unsupported PEF-load path that crashes (see ofci_compat_drivers_on()) — that sub-gate
 * stays default-OFF regardless of this gate's new default (unaffected by this change).
 *
 * FAITHFULNESS (source of every value — NOT invented):
 *   The `compatible` strings ARE the ROM Parcelfile `a`-column literals the matcher
 *   compares against (.../Parcels.src/Parcelfile) — authoritative by construction: a
 *   real PowerMac3,1 (Sawtooth/Core99) boot loads exactly these drivers, so its OF tree
 *   MUST carry these strings. Device PRESENCE cross-audited to Core99 Sawtooth: UniNorth
 *   PCI host, KeyLargo I/O, built-in GMAC ethernet, Cuda ADB/PM, KeyLargo ATA. DELIBERATELY
 *   OMITTED as absent-on-our-machine (would be a FORGE of hardware we don't have): grackle
 *   (Gossamer/B&W-G3 PCI host), pmu/via-pmu-* (laptop power mgmt — desktop uses Cuda),
 *   heathrow-ata (B&W-G3 mac-io ATA), bmac+/apple21143 (older ethernet), cmd646-ata (PCI
 *   card), cofb ("Non-existent hardware" placeholder), pci104c (CardBus/laptop), pciclass
 *   0c0010 (FireWire, boot-disk-only flag 0x200), nvram,flash (Sawtooth uses cuda nvram).
 *   The realmac/901 of-audit corpora are PARTIAL dumps (/, /cpus, /memory only — no mac-io
 *   subtree), so they cannot byte-confirm these carrier strings; the Parcelfile is the
 *   authoritative source. `make of-audit` audits these as hardware description.
 *
 * FAITHFUL-NOT-FORGE LINE (hard): this provisions ONLY name/device_type/compatible
 * (hardware description — we ARE the firmware). It does NOT write the
 * pef,AAPL,MacOS,PowerPC,* / code,AAPL,MacOS,name properties or CodePrepare/CodeRegister
 * nodes — those are the ROM parcel matcher's OUTPUT, produced by the ROM from this
 * faithful `compatible` INPUT. Forging the OUTPUT is the line we do not cross.
 *
 * RESIDUAL (measured PARTIAL, 2026-07-11-compat-fidelity-full-build-findings.md): on
 * Core99 only uni-north(prepare)+cuda(register) are pef,prepare/register carriers, so
 * the device-matched prepare set was already complete at the pilot; gmac/keylargo-ata
 * attach driver-family fragments (heap via driver CFM-load, not the prepare-search N).
 * The full 86KB->1.86MB heap ALSO needs the unconditional AAPL,CodePrepare/CodeRegister
 * `node` parcels (TimeManagerLib/NVRAMServicesLib/RTCServicesLib/NativePowerMgrLib/AGPLib/
 * EtherPrintfLib/StartLib) via the always-attach handler path (0x50001306 /
 * AAPL,prepare_order, Leg alpha partially authored) — that is a SEPARATE lever, not
 * more compatible carriers. Do NOT force it with a forge. Opt-out (NS_M18_OFCI_COMPAT=0)
 * -> byte-identical to the pre-2026-07-12 default-OFF behavior. */
static int ofci_compat_pilot_on(void)
{
	static int cached = -1;
	if (cached < 0) {
		/* Default-ON since 2026-07-12: opt-out with NS_M18_OFCI_COMPAT=0. */
		cached = MachineFrontierGate("NS_M18_OFCI_COMPAT") ? 1 : 0;
	}
	return cached;
}

/* Sub-gate: DRIVER-FAMILY carriers (gmac ethernet, keylargo-ata) — NS_M18_OFCI_COMPAT_DRIVERS.
 * Requires NS_M18_OFCI_COMPAT also on. DEFAULT-OFF even when the main gate is on.
 *
 * WHY SEPARATE + DEFAULT-OFF (MEASURED 2026-07-11, full-build-findings.md): the main gate's
 * uni-north(prepare)+cuda(register) carriers exercise the pef,AAPL,MacOS,PowerPC,{prepare,
 * register} cascade and are SAFE (the 2026-07-11 pilot parked cleanly at the then-current
 * #201 accl 0x50035fd0 -- a park that no longer exists; #201 is closed and the boot now
 * reaches Finder).  [2026-07-24: "cascade lever" framing dropped -- see the correction above;
 * these are fidelity carriers, not a #201 fix.] Adding the
 * gmac lanLib + keylargo-ata driver carriers makes their Parcelfile flag-0xc `prop` parcels
 * MATCH — which is faithful — but that fires the Trampoline's DRIVER/lanLib PEF attach+load
 * path, which HEAVY does not yet fully support: the 68k DR PEF relocation loop at 0x680691c8
 * (lwzu/stwu/lhau) faults DETERMINISTICALLY at guest EA 0x64040000 (host NATMEM_EMU
 * 0x440064040000) during PROGRAM #4 — EARLIER than the #201 park, i.e. a regression. The
 * carrier VALUES are faithful (Parcelfile a-column, present on Sawtooth); the crash is a
 * downstream PEF-loader gap, NOT a forge or a wrong compatible string. Gated OFF so the safe
 * prepare-cascade lever ships without the regression; opt-in only for driver-load bringup.
 * Do NOT force past this crash with a forge. Issues #201/#212/#194. */
static int ofci_compat_drivers_on(void)
{
	if (!ofci_compat_pilot_on()) return 0;
	static int cached = -1;
	if (cached < 0) {
		cached = MachineOfciCompatDriversEnabled() ? 1 : 0;
	}
	return cached;
}

/* ==================================================================== *
 *  #212 / s376 — CORRECTED device-matched via-cuda PowerMgrPlugin       *
 *  prop-parcel producer (NS_M18_POWERMGR_PARCEL, DEFAULT-ON/NewWorld).  *
 * ==================================================================== *
 *
 * WHY (s324..s375 investigation, in one paragraph): _PowerDispatch traps
 * dsCoreErr=12 because NativePowerMgrLib (NPM) never connects; NPM imports
 * `ThePluginDispatchTable` from PowerMgrPlugin (a 2-cycle SCC, s362), and
 * PowerMgrPlugin is never registered on HEAVY. PowerMgrPlugin is NOT a ROM
 * shared-lib and NOT an always-attach `node`-parcel — it is the via-cuda
 * device's machine-specific power-manager plugin, a DEVICE-MATCHED `prop`
 * parcel (ROM Parcelfile L95: type='prop', flags=0xc, compatible='cuda',
 * device_type='via-cuda', arch 'pwpc').
 *
 * THE ROM'S OWN MATCHER ALREADY RUNS ON HEAVY (s375, MEASURED). The 68k
 * device-matched matcher 0x500014e0 fires TWICE (once per its two driver
 * passes 0x500015c0/0x50001692). It creates an NR iterator (sel 0/7), walks
 * every `Devices:device-tree:` node (RegistryEntryIterate, sel 0xB), and per
 * node does RegistryPropertyGet (sel 0xFA @0x50001554) for key1
 * 'pef,AAPL,MacOS,PowerPC,register' -> value-ptr + size; if present it does a
 * second RegistryPropertyGet for key2 'code,AAPL,MacOS,name' -> name-ptr; then
 * jsr PREPARE 0x50001230(imgptr, len, nameptr, flag). PREPARE builds the
 * CFragLibraryInfo descriptor {+4=imgptr, +8=len, +0x18=inline Pascal name}
 * on-stack and calls sel-0xFFFC $AA5A -> MixedMode veneer 0x500ecac0 ->
 * RegisterCFragLibrary 0x500de280. So DISCOVERY + PREPARE + REGISTER are all
 * the ROM's; we author only the device-tree INPUT.
 *
 * THE MEASURED HEAVY GAP (s375): matcher 0x500014e2 HIT in-arena=2 (runs), both
 * drivers HIT, BUT the match-success branch 0x5000155e + PREPARE-in-matcher
 * 0x5000158a get 0 in-arena hits => the matcher iterates the device tree and
 * finds ZERO nodes carrying 'pef,AAPL,MacOS,PowerPC,register'. HEAVY's via-cuda
 * node carries name/device_type/compatible (ofci_compat_pilot_on) but NOT the
 * parcel props — because HEAVY's Trampoline never runs the device-matched
 * prop-parcel decompress/author pass that would emit them (upstream producer
 * unisolated; watchpoint-blocked, s375). So the passes RUN; the SOURCE is empty.
 *
 * WHY s374 WAS NO-GO (superseded): s374 authored the WRONG KEYS —
 * `AAPL,prepare_order`="PowerMgrPlugin" + a property literally NAMED
 * "PowerMgrPlugin". The device-matched matcher never reads those; it reads
 * 'pef,AAPL,MacOS,PowerPC,register' (value = the raw PEF image, size = its
 * length) + 'code,AAPL,MacOS,name' (value = the C-string library name). PROVEN
 * by m68k disasm of 0x500014e0 (RegistryPropertyGet key1 -> imgptr/len, key2 ->
 * nameptr) + 0x50001230 (descriptor +4=imgptr +8=len, name strcpy'd inline).
 *
 * WHAT THIS DOES (the CORRECTION): author, onto our via-cuda OF node, exactly
 * the two properties the ROM matcher reads:
 *   1. 'pef,AAPL,MacOS,PowerPC,register' = the REAL decompressed 0x39b0-byte
 *      `Joy!peffpwpc` PEF image (property VALUE == the raw PEF; property LEN ==
 *      the PEF length). RegistryPropertyGet hands the matcher a pointer to these
 *      bytes + the size; PREPARE wraps them into the CFragLibraryInfo descriptor.
 *   2. 'code,AAPL,MacOS,name' = "PowerMgrPlugin\0" (C string). PREPARE strcpy's
 *      it into the descriptor's inline name.
 * We do NOT call RegisterCFragLibrary and do NOT build the descriptor ourselves —
 * the ROM matcher 0x500014e0 (which ALREADY RUNS on HEAVY) does discovery +
 * PREPARE + REGISTER. We author the device-tree INPUT only.
 *
 * FAITHFULNESS — data is 100% real, no fabrication (extract_via_cuda_prop_parcel
 * below, reused verbatim from s374's proven-faithful extractor): the name and the
 * 0x39b0-byte PEF are DECOMPRESSED from the user's OWN ROM asset's real 'prcl'
 * toolbox-parcels container (the same band trampoline_loader.cpp:313 slices), by
 * walking it for the `prop`/flag-0xc parcel whose header carries compatible='cuda'
 * + device_type='via-cuda' + a 'pef,AAPL,MacOS,PowerPC,register' lzss descriptor
 * + a 'code,AAPL,MacOS,name' cstr — i.e. the ROM's own device-match keys.
 * Nothing is invented; md5 c5eb2c9147a215f48676cf79cc01f941 matches oracle s367.
 *
 * HONEST CLASSIFICATION (poke-ledger): INPUT-authoring, faithful-leaning but it
 * STILL crosses the openfirmware_ci.cpp:643-647 "do not write the pef,AAPL,
 * MacOS,PowerPC,* / code,AAPL,MacOS,name properties" line — those props are the
 * ROM prop-parcel matcher's OUTPUT, which on a real boot the Trampoline emits
 * from the compressed 'prcl' band. We produce that property ourselves (with real
 * decompressed data) because HEAVY's upstream decompress/author pass does not
 * run (s372/s375). This is the CLOSEST-TO-FAITHFUL lever available: the parcel
 * IS a device-tree property definition ("author property P onto the
 * compatible-matched node"), and the ROM does the actual discovery+register.
 * The fully-faithful version makes the ROM's OWN decompress pass run (s372: the
 * host-hook shortcuts are closed, faithful-B collapses into A'); until that
 * upstream trigger is isolated, this producer stand-in supplies the property.
 * DEFAULT-ON for NewWorld (s376 GO: clears the _PowerDispatch dsCoreErr=12 park,
 * boot advances 0x500047b0 -> 0x50009ca4; approved 2026-07-18). POKE-LEDGER:
 * producer stand-in (real ROM PEF, ROM does the connect) — retire when the ROM's
 * own prop-parcel decompress pass fires on HEAVY (s372 lever A'). Force off with
 * NS_M18_POWERMGR_PARCEL=0. */
static int ofci_powermgr_parcel_on(void)
{
	static int cached = -1;
	if (cached < 0)
		cached = MachineFrontierGate("NS_M18_POWERMGR_PARCEL") ? 1 : 0;
	return cached;
}

/* Read the user's ROM asset, slice its compressed 'prcl' toolbox-parcels
 * container, and DECOMPRESS the device-matched via-cuda PowerMgrPlugin prop
 * parcel out of it. On success returns a malloc'd PEF buffer (caller owns) via
 * *pef_out / *pef_len_out and the parcel's library name via name_out; returns 1.
 * Returns 0 (and emits a [POWERMGR-PARCEL] reason) on any miss — the caller then
 * authors nothing (fail-closed, never a forge). Self-contained: mirrors
 * trampoline_loader.cpp's slice_compressed_prcl + rom_decode.hpp decode_lzss.
 * Reused verbatim from s374 (proven-faithful extraction; only the CALLER's
 * authored property keys are corrected in s376). */
/* Shared ROM 'prcl' device-matched prop-parcel extractor. Walks the compressed
 * 'prcl' container in the user's ROM for a 'prop' parcel matching key_a / key_b
 * and extracts the entry named `prop_tag` (and optional library name entry
 * `code,AAPL,MacOS,name`). Fail-closed: returns 0 on any miss. */
static int extract_rom_prop_parcel(const char *key_a, const char *key_b,
                                   const char *prop_tag,
                                   uint8_t **pef_out, uint32_t *pef_len_out,
                                   char *name_out, size_t name_sz)
{
	*pef_out = NULL; *pef_len_out = 0; if (name_sz) name_out[0] = '\0';

	const char *rom_path = PrefsFindString("rom");
	if (!rom_path || !rom_path[0]) {
		fprintf(stderr, "[POWERMGR-PARCEL] no 'rom' pref set — authoring nothing\n");
		return 0;
	}
	FILE *f = fopen(rom_path, "rb");
	if (!f) { fprintf(stderr, "[POWERMGR-PARCEL] cannot open ROM '%s'\n", rom_path); return 0; }
	fseek(f, 0, SEEK_END); long fl = ftell(f); fseek(f, 0, SEEK_SET);
	if (fl < 11 || fl > 64 * 1024 * 1024) { fclose(f); fprintf(stderr, "[POWERMGR-PARCEL] bad ROM size\n"); return 0; }
	uint8_t *data = (uint8_t *)malloc((size_t)fl + 1);
	if (!data) { fclose(f); return 0; }
	size_t got = fread(data, 1, (size_t)fl, f);
	fclose(f);
	if (got != (size_t)fl) { free(data); return 0; }
	data[fl] = '\0';

	if (memcmp(data, "<CHRP-BOOT>", 11) != 0) {
		free(data); fprintf(stderr, "[POWERMGR-PARCEL] ROM is not a <CHRP-BOOT> container\n"); return 0;
	}
	uint32_t coff = 0, csiz = 0;
	char parse_err[160] = {0};
	if (!rom_parse_compressed_prcl_range(data, (size_t)fl, &coff, &csiz,
	                                     NULL, parse_err, sizeof parse_err)) {
		free(data); fprintf(stderr, "[POWERMGR-PARCEL] no valid compressed prcl range (%s)\n",
		                    parse_err); return 0;
	}
	uint8_t *C = data + coff;                 /* the 'prcl' container */
	if (memcmp(C, "prcl", 4) != 0) {
		free(data); fprintf(stderr, "[POWERMGR-PARCEL] container magic is not 'prcl'\n"); return 0;
	}

	#define BE32(base,o) (((uint32_t)(base)[(o)+0]<<24)|((uint32_t)(base)[(o)+1]<<16)| \
	                       ((uint32_t)(base)[(o)+2]<<8)|((uint32_t)(base)[(o)+3]))
	int result = 0;
	uint32_t p = 0x14;
	while ((uint64_t)p + 0x58u <= csiz) {
		uint32_t nxt   = BE32(C, p + 0x00);
		uint32_t flags = BE32(C, p + 0x0c);
		uint32_t n_ent = BE32(C, p + 0x10);
		uint32_t esz   = BE32(C, p + 0x14);
		bool is_prop   = (memcmp(C + p + 4, "prop", 4) == 0);
		char pa[33], pb[33];
		memcpy(pa, C + p + 0x18, 32); pa[32] = '\0';
		memcpy(pb, C + p + 0x38, 32); pb[32] = '\0';
		const bool pair_match =
		    (strcmp(pa, key_a) == 0 && strcmp(pb, key_b) == 0) ||
		    (strcmp(pa, key_b) == 0 && strcmp(pb, key_a) == 0);
		if (is_prop && (flags & 0xcu) && esz >= 0x3cu && pair_match) {
			uint8_t *pef = NULL;
			uint32_t pef_len = 0;
			for (uint32_t e = 0; e < n_ent; ++e) {
				const uint64_t eo64 = (uint64_t)p + 0x58u + (uint64_t)e * esz;
				if (eo64 + 0x3cu > csiz)
					break;
				const uint32_t eo = (uint32_t)eo64;
				char ename[33];
				memcpy(ename, C + eo + 0x1c, 32);
				ename[32] = '\0';
				uint32_t unc  = BE32(C, eo + 0x0c);
				uint32_t comp = BE32(C, eo + 0x14);
				uint32_t src  = BE32(C, eo + 0x18);
				if (strcmp(ename, "code,AAPL,MacOS,name") == 0 && name_out && name_sz > 0) {
					if (src < csiz) {
						uint32_t k = src;
						while (k < csiz && C[k] && (k - src) < name_sz - 1) {
							name_out[k - src] = (char)C[k];
							k++;
						}
						name_out[(k - src < name_sz) ? (k - src) : name_sz - 1] = '\0';
					}
				} else if (!pef && strcmp(ename, prop_tag) == 0 &&
				           unc >= 12 && unc <= 0x80000 && comp > 0 &&
				           (uint64_t)src + comp <= csiz) {
					uint8_t *buf = (uint8_t *)malloc(unc + 16);
					if (buf) {
						memset(buf, 0, unc + 16);
						if (memcmp(C + eo + 8, "lzss", 4) == 0)
							decode_lzss(C + src, buf, (int)comp);
						else
							memcpy(buf, C + src, unc < comp ? unc : comp);
						if (memcmp(buf, "Joy!peff", 8) == 0) {
							pef = buf;
							pef_len = unc;
						} else {
							free(buf);
						}
					}
				}
			}
			if (pef) {
				*pef_out = pef;
				*pef_len_out = pef_len;
				result = 1;
				fprintf(stderr, "[POWERMGR-PARCEL] extracted prop parcel '%s'/'%s' (%s) "
				        "@container+0x%x (PEF %u bytes) from ROM '%s'\n",
				        key_a, key_b, name_out && name_out[0] ? name_out : prop_tag,
				        p, pef_len, rom_path);
				break;
			}
		}
		if (nxt <= p) break;
		p = nxt;
	}
	#undef BE32
	free(data);
	if (!result)
		fprintf(stderr, "[POWERMGR-PARCEL] no prop parcel '%s'/'%s' (%s) found\n",
		        key_a, key_b, prop_tag);
	return result;
}

static int extract_via_cuda_prop_parcel(uint8_t **pef_out, uint32_t *pef_len_out,
                                        char *name_out, size_t name_sz)
{
	return extract_rom_prop_parcel("cuda", "via-cuda",
	                               "pef,AAPL,MacOS,PowerPC,register",
	                               pef_out, pef_len_out, name_out, name_sz);
}

static void attach_parcel_pef_props(struct of_node *node, const char *key_a,
                                    const char *key_b, const char *pef_prop_name,
                                    bool include_code_name)
{
	uint8_t *pef = NULL;
	uint32_t len = 0;
	char lib_name[64];
	if (!extract_rom_prop_parcel(key_a, key_b, pef_prop_name,
	                             &pef, &len, lib_name, sizeof lib_name))
		return;
	node_add_prop(node, pef_prop_name, pef, (int)len, false);
	struct of_prop *pf = node->props; while (pf && pf->next) pf = pf->next;
	if (pf) pf->owned = true;
	if (include_code_name && lib_name[0]) {
		char *name_dup = strdup(lib_name);
		if (name_dup) {
			node_add_prop(node, "code,AAPL,MacOS,name",
			              name_dup, (int)strlen(name_dup) + 1, false);
			struct of_prop *pn = node->props; while (pn && pn->next) pn = pn->next;
			if (pn) pn->owned = true;
		}
	}
}

/* #194 s402: the KeyLargo ATA AIM 'driver' parcel producer. Mac OS 9 uses ATA
 * Manager 4.0 (modular); the hardware-specific KeyLargo ATA Interface Module
 * (AIM) must attach to the ata-3 node, register its bus, and probe dev 0/1 --
 * only then does ATA_GetDevConfig ($AAF1) succeed and the ATADisk load/CSOD
 * event loop (the milestone-5 park) converge. The AIM is a ROM 'prop'/flags-0xc
 * parcel (Parcelfile L114, container+0x20534c): match key 'keylargo-ata' (+0x18),
 * lzss PEF (+0x60), descriptor 'driver,AAPL,MacOS,PowerPC' (+0x74). Structurally
 * identical to the PowerMgrPlugin parcel s376/#304 authored successfully -- we
 * decompress the REAL AIM PEF from the user's own ROM and author it onto ata-3
 * under the driver key so the ROM's OWN native-driver-loader connects it (we do
 * NOT call RegisterCFragLibrary / forge state). Self-contained extractor (mirrors
 * extract_via_cuda_prop_parcel; kept separate to leave the proven PowerMgr path
 * untouched -- factor the shared 'prcl' slice later). Fail-closed: any miss
 * authors nothing. Needs NS_M18_DT_MIRROR_FULL (the AIM PEF-load touches the DT
 * past 0x64040000) + dev_ata behind the node. */
static int extract_keylargo_ata_driver_parcel(uint8_t **pef_out, uint32_t *pef_len_out)
{
	*pef_out = NULL; *pef_len_out = 0;
	const char *rom_path = PrefsFindString("rom");
	if (!rom_path || !rom_path[0]) { fprintf(stderr, "[KEYLARGO-ATA-PARCEL] no 'rom' pref\n"); return 0; }
	FILE *f = fopen(rom_path, "rb");
	if (!f) { fprintf(stderr, "[KEYLARGO-ATA-PARCEL] cannot open ROM '%s'\n", rom_path); return 0; }
	fseek(f, 0, SEEK_END); long fl = ftell(f); fseek(f, 0, SEEK_SET);
	if (fl < 11 || fl > 64 * 1024 * 1024) { fclose(f); fprintf(stderr, "[KEYLARGO-ATA-PARCEL] bad ROM size\n"); return 0; }
	uint8_t *data = (uint8_t *)malloc((size_t)fl + 1);
	if (!data) { fclose(f); return 0; }
	size_t got = fread(data, 1, (size_t)fl, f); fclose(f);
	if (got != (size_t)fl) { free(data); return 0; }
	data[fl] = '\0';
	if (memcmp(data, "<CHRP-BOOT>", 11) != 0) { free(data); fprintf(stderr, "[KEYLARGO-ATA-PARCEL] not a <CHRP-BOOT> container\n"); return 0; }
	uint32_t coff = 0, csiz = 0;
	char parse_err[160] = {0};
	if (!rom_parse_compressed_prcl_range(data, (size_t)fl, &coff, &csiz,
	                                     NULL, parse_err, sizeof parse_err)) {
		free(data); fprintf(stderr, "[KEYLARGO-ATA-PARCEL] no valid compressed prcl range (%s)\n",
		                    parse_err); return 0;
	}
	uint8_t *C = data + coff;
	if (memcmp(C, "prcl", 4) != 0) { free(data); fprintf(stderr, "[KEYLARGO-ATA-PARCEL] container magic not 'prcl'\n"); return 0; }
	#define BE32(base,o) (((uint32_t)(base)[(o)+0]<<24)|((uint32_t)(base)[(o)+1]<<16)| \
	                       ((uint32_t)(base)[(o)+2]<<8)|((uint32_t)(base)[(o)+3]))
	int result = 0; uint32_t p = 0x14;
	auto memfind = [](const uint8_t *hay, uint32_t n, const char *needle) -> int {
		uint32_t ln = (uint32_t)strlen(needle);
		if (ln == 0 || ln > n) return -1;
		for (uint32_t i = 0; i + ln <= n; i++) if (memcmp(hay + i, needle, ln) == 0) return (int)i;
		return -1;
	};
	while (p + 16 <= csiz) {
		uint32_t nxt   = BE32(C, p + 0x00);
		uint32_t flags = BE32(C, p + 0x0c);
		bool is_prop   = (memcmp(C + p + 4, "prop", 4) == 0);
		uint32_t hi    = (nxt && nxt <= csiz) ? nxt : csiz;
		uint32_t region = hi - p; if (region > 0x400) region = 0x400;   /* header window */
		if (is_prop && (flags & 0xc) && region > 0x40) {
			uint8_t *H = C + p;
			bool has_kla = memfind(H, region, "keylargo-ata") >= 0;
			int drv_tag  = memfind(H, region, "driver,AAPL,MacOS,PowerPC");
			int lz       = memfind(H, region, "lzss");
			if (has_kla && drv_tag >= 0 && lz >= 0) {
				uint32_t unc  = BE32(H, lz + 4);    /* uncompressed size */
				uint32_t comp = BE32(H, lz + 12);   /* compressed size   */
				uint32_t src  = BE32(H, lz + 16);   /* lzss src = container offset */
				if (unc >= 12 && unc <= 0x80000 && comp > 0 && (uint64_t)src + comp <= csiz) {
					uint8_t *pef = (uint8_t *)malloc(unc + 16);
					if (pef) {
						memset(pef, 0, unc + 16);
						decode_lzss(C + src, pef, (int)comp);
						if (memcmp(pef, "Joy!peff", 8) == 0) {
							*pef_out = pef; *pef_len_out = unc; result = 1;
							fprintf(stderr, "[KEYLARGO-ATA-PARCEL] extracted keylargo-ata AIM driver "
							        "parcel @container+0x%x (PEF %u bytes, lzss src+0x%x comp=0x%x) "
							        "from ROM '%s'\n", p, unc, src, comp, rom_path);
						} else {
							free(pef);
							fprintf(stderr, "[KEYLARGO-ATA-PARCEL] decompressed blob not a PEF "
							        "(%02x%02x%02x%02x)\n", pef[0], pef[1], pef[2], pef[3]);
						}
					}
				}
				break;
			}
		}
		if (nxt <= p) break;
		p = nxt;
	}
	#undef BE32
	free(data);
	if (!result) fprintf(stderr, "[KEYLARGO-ATA-PARCEL] no keylargo-ata AIM driver parcel found\n");
	return result;
}

/* #194 s402: gate for the KeyLargo ATA AIM parcel producer (default-OFF -- it
 * pulls in the driver-parcel CFM connect path, which is milestone-scale and
 * needs dev_ata + NS_M18_DT_MIRROR_FULL alongside; promote once it clears the
 * milestone-5 park with the gate battery green). */
static int ofci_keylargo_ata_parcel_on(void)
{
	static int cached = -1;
	if (cached < 0) cached = MachineKeylargoAtaParcelEnabled() ? 1 : 0;
	return cached;
}

/* #328 Stage-C v4: the COFB display driver parcel producer -- the faithful
 * attach channel closed by reading the ROM's own Parcelfile. Mirrors
 * extract_keylargo_ata_driver_parcel() above (same 'prcl' container, same
 * BE32/memfind/lzss-decode idiom) with the COFB parcel's own match criteria,
 * confirmed by direct recon against our 9.0.1 ROM asset before writing this
 * (a Python walk of the SAME container-slice + nxt-chain logic used here):
 * a 'prop' parcel with flags == 0x08 (not ATA's/PowerMgr's 0xc -- this parcel
 * matches on device_type alone) is reached as the 5th 'prop' parcel in the
 * chain, at container offset 0x1f7804, carrying BOTH match-key literals
 * 'cofb' (the compatible value the parcel stamps) and 'display' (the
 * device_type it matches), a 'driver,AAPL,MacOS,PowerPC' descriptor, and an
 * 'lzss' tag (unc=31040 comp=16997 src=container+0x1f7898) whose decompressed
 * bytes this function additionally verifies start with the PEF magic
 * 'Joy!peff' before accepting anything -- hard fail-closed, never a partial
 * or fabricated author. NOTE: the container offset actually found (0x1f7804)
 * is the PARCEL RECORD start (nxt@+0/type@+4/...*flags@+0xc, same field
 * layout as the other extractors) -- 4 bytes before where the literal ASCII
 * "prop" text sits, which is what a raw offset citation of "0x1f7808" would
 * point at. The scan below does not hardcode either offset; it walks the
 * chain from the container head like extract_keylargo_ata_driver_parcel(),
 * so it is immune to the exact byte position (which is ROM-version-specific
 * by construction) and self-verifies via the key/descriptor literals instead. */
static int extract_cofb_display_driver_parcel(uint8_t **pef_out, uint32_t *pef_len_out)
{
	*pef_out = NULL; *pef_len_out = 0;
	const char *rom_path = PrefsFindString("rom");
	if (!rom_path || !rom_path[0]) { fprintf(stderr, "[COFB-PARCEL] no 'rom' pref\n"); return 0; }
	FILE *f = fopen(rom_path, "rb");
	if (!f) { fprintf(stderr, "[COFB-PARCEL] cannot open ROM '%s'\n", rom_path); return 0; }
	fseek(f, 0, SEEK_END); long fl = ftell(f); fseek(f, 0, SEEK_SET);
	if (fl < 11 || fl > 64 * 1024 * 1024) { fclose(f); fprintf(stderr, "[COFB-PARCEL] bad ROM size\n"); return 0; }
	uint8_t *data = (uint8_t *)malloc((size_t)fl + 1);
	if (!data) { fclose(f); return 0; }
	size_t got = fread(data, 1, (size_t)fl, f); fclose(f);
	if (got != (size_t)fl) { free(data); return 0; }
	data[fl] = '\0';
	if (memcmp(data, "<CHRP-BOOT>", 11) != 0) { free(data); fprintf(stderr, "[COFB-PARCEL] not a <CHRP-BOOT> container\n"); return 0; }
	uint32_t coff = 0, csiz = 0;
	char parse_err[160] = {0};
	if (!rom_parse_compressed_prcl_range(data, (size_t)fl, &coff, &csiz,
	                                     NULL, parse_err, sizeof parse_err)) {
		free(data); fprintf(stderr, "[COFB-PARCEL] no valid compressed prcl range (%s)\n",
		                    parse_err); return 0;
	}
	uint8_t *C = data + coff;
	if (memcmp(C, "prcl", 4) != 0) { free(data); fprintf(stderr, "[COFB-PARCEL] container magic not 'prcl'\n"); return 0; }
	#define BE32(base,o) (((uint32_t)(base)[(o)+0]<<24)|((uint32_t)(base)[(o)+1]<<16)| \
	                       ((uint32_t)(base)[(o)+2]<<8)|((uint32_t)(base)[(o)+3]))
	int result = 0; uint32_t p = 0x14;
	auto memfind = [](const uint8_t *hay, uint32_t n, const char *needle) -> int {
		uint32_t ln = (uint32_t)strlen(needle);
		if (ln == 0 || ln > n) return -1;
		for (uint32_t i = 0; i + ln <= n; i++) if (memcmp(hay + i, needle, ln) == 0) return (int)i;
		return -1;
	};
	while (p + 16 <= csiz) {
		uint32_t nxt   = BE32(C, p + 0x00);
		uint32_t flags = BE32(C, p + 0x0c);
		bool is_prop   = (memcmp(C + p + 4, "prop", 4) == 0);
		uint32_t hi    = (nxt && nxt <= csiz) ? nxt : csiz;
		uint32_t region = hi - p; if (region > 0x400) region = 0x400;   /* header window */
		if (is_prop && flags == 0x08 && region > 0x40) {
			uint8_t *H = C + p;
			bool has_cofb    = memfind(H, region, "cofb") >= 0;
			bool has_display = memfind(H, region, "display") >= 0;
			int drv_tag = memfind(H, region, "driver,AAPL,MacOS,PowerPC");
			int lz      = memfind(H, region, "lzss");
			if (has_cofb && has_display && drv_tag >= 0 && lz >= 0) {
				uint32_t unc  = BE32(H, lz + 4);    /* uncompressed size */
				uint32_t comp = BE32(H, lz + 12);   /* compressed size   */
				uint32_t src  = BE32(H, lz + 16);   /* lzss src = container offset */
				if (unc >= 12 && unc <= 0x80000 && comp > 0 && (uint64_t)src + comp <= csiz) {
					uint8_t *pef = (uint8_t *)malloc(unc + 16);
					if (pef) {
						memset(pef, 0, unc + 16);
						decode_lzss(C + src, pef, (int)comp);
						if (memcmp(pef, "Joy!peff", 8) == 0) {
							*pef_out = pef; *pef_len_out = unc; result = 1;
							fprintf(stderr, "[COFB-PARCEL] extracted cofb display driver "
							        "parcel @container+0x%x (flags=0x%x PEF %u bytes, lzss "
							        "src+0x%x comp=0x%x) from ROM '%s'\n",
							        p, flags, unc, src, comp, rom_path);
						} else {
							free(pef);
							fprintf(stderr, "[COFB-PARCEL] decompressed blob not a PEF "
							        "(%02x%02x%02x%02x) -- authoring nothing (fail-closed)\n",
							        pef[0], pef[1], pef[2], pef[3]);
						}
					}
				} else {
					fprintf(stderr, "[COFB-PARCEL] found the cofb/display keys + lzss tag "
					        "@container+0x%x but the lzss geometry looks wrong "
					        "(unc=%u comp=%u src=0x%x) -- authoring nothing (fail-closed)\n",
					        p, unc, comp, src);
				}
				break;
			}
		}
		if (nxt <= p) break;
		p = nxt;
	}
	#undef BE32
	free(data);
	if (!result) fprintf(stderr, "[COFB-PARCEL] no cofb display driver parcel found "
	                             "(flags=0x08 + 'cofb' + 'display' + 'driver,AAPL,MacOS,PowerPC' + 'lzss') "
	                             "-- authoring nothing (fail-closed)\n");
	return result;
}

/* #328 Stage-C v4: gate for the COFB display driver parcel producer
 * (default-OFF until the A/B). Same risk class as the KeyLargo ATA AIM
 * parcel above: this pulls in the driver-parcel CFM connect/PEF-load path on
 * the /display node, which a sibling task is A/B-ing separately for whether
 * that load path still crashes on HEAVY -- this implementation lands either
 * way; the confirmer boot decides promotion. */
static int ofci_cofb_parcel_on(void)
{
	static int cached = -1;
	if (cached < 0) cached = MachineCofbParcelEnabled() ? 1 : 0;
	return cached;
}

/* ---- OF-CI /chosen instance-handle fidelity gate (PR #211, #212, #194) ----
 *
 * WHY: `make of-audit` COMPLETENESS measured two MED gaps the ROM actually
 * queries and we returned NOT-FOUND — getprop(/chosen,"nvram") (2 hits) and
 * getprop(/chosen,"interrupt-controller") (1 hit). Real Apple Open Firmware
 * publishes these on /chosen as INSTANCE handles (ihandles): the ROM getprops
 * the ihandle, then does instance-to-package on it to reach the nvram / PIC
 * PACKAGE node (exactly the memory/mmu contract already served just below).
 * With NOT-FOUND the ROM sees ihandle 0 -> instance-to-package(0)=0 and cannot
 * locate the nvram / interrupt-controller package by the /chosen shortcut.
 *
 * WHY THIS WAY (ihandle into an existing package): both target PACKAGE nodes
 * already exist in this tree — nvram (mac-io child, "nvram"/device_type=nvram)
 * and the PIC ("interrupt-controller@40000"). Wiring is the SAME faithful
 * pattern the memory/mmu/stdin/stdout block uses: ihandle_open(pkg) then
 * node_add_ihandle(chosen, name, ih). The ihandle VALUE is our runtime instance
 * numbering (as with memory/mmu) — faithful in STRUCTURE (property present +
 * resolves via instance-to-package to the correct package), which is the
 * contract the ROM consumes. No new machinery: OF_MAX_IHANDLES=64, we use 5.
 *
 * WHY NO /chosen "rtc": the audit demand shows the ROM never getprops
 * /chosen rtc (0 hits) — adding an unqueried ihandle would be scaffolding the
 * boot never feels (forging shape). Left out; add only if a future capture
 * measures the demand. (DEFERRED in #212 with a source note.)
 *
 * ALTERNATIVES: (a) fold under NS_M18_OFCI_MACIO_CELLS — rejected, same A/B
 * hygiene reason as the mac-io gate (each fidelity fix gets its own opt-out).
 * (b) unconditional — rejected, keep the opt-out for downstream A/B.
 *
 * BLOCKERS / scope: NewWorld-only (of_ci_create_core99 only runs on the
 * NS_M18/NewWorld trampoline path). Default ON: a more-faithful /chosen is
 * simply more correct. This is a FIDELITY fix, NOT a #201/#194 park fix —
 * expect the boot to park identically at the accl wall (#201, #194-gated). */
static int ofci_chosen_ihandles_on(void)
{
	static int cached = -1;
	if (cached < 0) {
		/* default ON: only an explicit "0" disables it. */
		cached = MachineFrontierGate("NS_M18_OFCI_CHOSEN_IHANDLES") ? 1 : 0;
	}
	return cached;
}

/* #284: serve /chosen "interrupt-controller" as a PHANDLE (default-OFF for the A/B).
 * Rationale + the measurement that forced it: the publish site below. */
static int ofci_ic_phandle_on(void)
{
	static int cached = -1;
	if (cached < 0) {
		/* DEFAULT-ON (#284/#288): a phandle is what the ROM actually consumes -- it
		 * getprops this cell and immediately uses it as a phandle, never calling
		 * instance-to-package. With the ihandle it read the WRONG NODE and could not
		 * identify its interrupt controller (getprop(compatible) -> NOT FOUND); with the
		 * phandle it reads "chrp,open-pic". Confirmed by the CONSUMER, not by assertion.
		 * Same precedent as ofci_chosen_ihandles_on(): a more-faithful /chosen is simply
		 * more correct. Opt out with NS_M18_OFCI_IC_PHANDLE=0. */
		cached = MachineFrontierGate("NS_M18_OFCI_IC_PHANDLE") ? 1 : 0;
	}
	return cached;
}
/* #284: serve the open-pic as a real 2-cell {source#, sense} interrupt domain
 * (#interrupt-cells=2 + sense cells on every child tuple + the interrupt-map rows).
 * Default-OFF for the A/B. Rationale: the IRQ_CUDA2 constant block. */
static int ofci_ic_cells2_on(void)
{
	static int cached = -1;
	if (cached < 0) {
		/* DEFAULT-ON (#284/#288): open-pic is a TWO-cell {source, sense} domain. MEASURED
		 * against the same-machine PowerMac3,1 ofctl reference (#interrupt-cells=2,
		 * #address-cells=0) and against every real KeyLargo `interrupts` tuple, which is
		 * 2 cells wide (via-pmu: <00000019 00000001> = src 0x19, sense 1 = LEVEL). Serving
		 * 1 cell handed the ROM half a tuple, with no sense cell and 12-byte interrupt-map
		 * rows where the domain needs 20. Opt out with NS_M18_OFCI_IC_CELLS2=0. */
		cached = MachineFrontierGate("NS_M18_OFCI_IC_CELLS2") ? 1 : 0;
	}
	return cached;
}
/* #288: serve the STANDARD IEEE-1275 `interrupts` property alongside our legacy
 * `AAPL,interrupts`.
 *
 * WHY: the Trampoline's interrupt/vector builder getprops BOTH names. Enumerated
 * statically from the executed binary (MacOS.elf data 0x0010488e-0x0010512c -- see
 * docs/archive/2026-07/planning/newsheep/2026-07-14-288-builder-property-demand.md). We serve
 * AAPL,interrupts and have NEVER served `interrupts`. That builder is what fills
 * NKHWInfo.VectorLookupTable / VectorMaskTable / OpenPICBaseAddr (irp+0xf10/0xf14/0xf18)
 * -- all THREE are zero on every one of our boots, which is exactly why the NanoKernel
 * has no PIC base and cannot EOI our controller (#284).
 *
 * WHY THIS WAY: real Apple hardware publishes `interrupts`, and in the SAME 2-cell
 * {source, sense} encoding we already landed for AAPL,interrupts in PR #285. Verbatim
 * from the KeyLargo reference dump (oracle-corpus/of-devicetree-powerbook6-4-ioreg.txt):
 *
 *     via-pmu@16000    "interrupts" = <00000019 00000001>    src 0x19, sense 1 = LEVEL
 *
 * Same source number, same shape, same values we already serve. We are not inventing a
 * value -- we are publishing a proven one under the name the consumer actually asks for.
 * So this reuses the IRQ_*2 constants verbatim; there is no second source of truth.
 *
 * ALTERNATIVES REJECTED: (a) rename AAPL,interrupts -> interrupts. Rejected: the builder
 * getprops BOTH, and AAPL,interrupts is measured-consumed today (the machine-description
 * walker reads it). Serve both, as real hardware does. (b) 1-cell interrupts. Rejected:
 * open-pic is a 2-cell domain (#interrupt-cells=2, measured vs the PowerMac3,1 ofctl
 * reference); a 1-cell tuple is half a tuple.
 *
 * SCOPE: requires the 2-cell domain (ofci_ic_cells2_on), which is now default-ON.
 *
 * THE GATE (was): with NS_NW_HOST_IRQ=0 and NO host staging, [+0xf18]/[+0xf14]/[+0xf10]
 * must populate THEMSELVES. ★ MET + FLIPPED DEFAULT-ON 2026-07-17 (s319, host-independent
 * A/B): serving `interrupts` makes the Trampoline builder fill the interrupt-source table
 * from the STANDARD property it getprops -- low-mem VectorLookupTable 0x3f80 goes from
 * 0xffffffff (SKIP) to the oracle source words `0025 0024 0019`, and NKHWInfo +0x80 to
 * 0x00190002 (src 0x19). This fill is HOST-INDEPENDENT (measured on the un-staged cells
 * 0x3f80/+0x80, not the host-staged irp copies), so it is a genuine producer fix, not a
 * host artifact. It is also a real boot advance (drop it -> the boot parks earlier at the
 * producer-starvation wall, hwm 6066; with it -> reaches _PowerDispatch). Faithful (KeyLargo
 * `interrupts` = <00000019 00000001>, real Apple publishes it), gate-opt-out byte-identical,
 * NewWorld-only (OldWorld never builds this tree, so `make e2e`/8.6 is unaffected). Opt out
 * with NS_M18_OFCI_INTERRUPTS=0. Part of #288 / epic #286; validated PR #304 (s319). */
static int ofci_interrupts_on(void)
{
	static int cached = -1;
	if (cached < 0) {
		/* Default-ON since 2026-07-17 (s319): opt-out with NS_M18_OFCI_INTERRUPTS=0. */
		cached = MachineFrontierGate("NS_M18_OFCI_INTERRUPTS") ? 1 : 0;
	}
	return cached;
}
/* Diagnostic A/B for the raw legacy input.  The Trampoline derives a fresh
 * AAPL,interrupts property from standard `interrupts`; if both are present in
 * its packed output, the ROM OF->NR importer stops on the duplicate before the
 * following AAPL,interrupt-index.  Default ON preserves the checkpoint while
 * NS_M18_OFCI_AAPL_INTERRUPTS=0 tests the no-duplicate producer path. */
static int ofci_aapl_interrupts_on(void)
{
	static int cached = -1;
	if (cached < 0) {
		cached = MachineFrontierGate("NS_M18_OFCI_AAPL_INTERRUPTS") ? 1 : 0;
	}
	return cached;
}
/* Diagnostic A/B for the Core99 legacy-ESCC interrupt topology.  Real Apple
 * trees do not flatten both serial channels into one `escc` node: they expose
 * an escc-legacy/chrp,es1 parent with ch-a/chrp,es4 and ch-b/chrp,es5 children.
 * The ROM Trampoline has explicit descriptors for precisely those identities;
 * its own OF->machine-description producer otherwise leaves SCCAIntVect and
 * SCCBIntVect at the 0x0800 "not found" sentinel even though the generic
 * VectorLookupTable contains 0x25/0x24.
 *
 * The node SHAPE is measured on real Apple Core99 trees (PowerMac3,1 raw ofctl
 * capture and the in-tree PowerBook6,4 ioreg capture).  The two interrupt
 * source values describe OUR actual wiring (OPENPIC_IRQ_ESCC_A/B, also the
 * QEMU behavioral oracle), not the differing per-machine Apple source values.
 * Only the one serial-device interrupt line we model is advertised; the real
 * nodes' additional DBDMA lines are deliberately omitted because this machine
 * does not implement those engines.  The producer A/B clears the exact
 * 0x5000e8f6 SCC-vector liveness wall; keep default OFF until the full native
 * trajectory owns the machine-description composition.
 */
static int ofci_escc_topology_on(void)
{
	static int cached = -1;
	if (cached < 0) {
		cached = MachineOfciEsccTopologyEnabled() ? 1 : 0;
	}
	return cached;
}
/* #235 Track-2: claim-placement DIRECTION gate (NS_M18_OFCI_CLAIM_TOPDOWN, default-OFF).
 * MEASURED reference (docs/archive/2026-07/planning/newsheep/2026-07-11-openbios-prepare-oracle.md §3,
 * oracle-corpus/openbios-memmap-901.json): real OpenBIOS answers IEEE-1275 anywhere-claims
 * TOP-DOWN from the top of RAM (find_area reverse), so driver-prepare claims land HIGH,
 * just below the ROM copy. Our historical allocator is BOTTOM-UP from a 16 MB floor
 * (claim_base), i.e. the opposite region.
 *   This is BEHAVIOR-CHANGING (it moves the guest-physical addresses `claim` hands the
 * Trampoline, which relocates/jumps into claimed regions), off the #201 critical path
 * (the accl park is a faithful MemMgr coalesce-gap, not OF placement -- HANDOFF 2026-07-11),
 * and NOT measured by `make of-audit` (of-audit tests device-tree properties, not the
 * runtime claim allocator). So it ships DEFAULT-OFF pending the A/B the oracle doc calls
 * for (follow-up #2: flip and measure the #201 park byte-for-byte). Gate-OFF is
 * byte-identical to the historical bump allocator (only the getenv read is added).
 * POKE-LEDGER: FAITHFUL-when-on (matches OpenBIOS direction), default-OFF for safety. */
static int ofci_claim_topdown_on(void)
{
	static int cached = -1;
	if (cached < 0) {
		cached = MachineOfciClaimTopdownEnabled() ? 1 : 0;   /* default OFF */
	}
	return cached;
}

/* ── /chosen/bootpath format ──────────────────────────────────────────────────────
 *
 * DEFAULT (BOOTPATH_DISK below) = "/pci@f2000000/mac-io@c/ata-3@20000/disk@1", the
 * canonical OF device path used by the OF-CI finddevice / byte-stream disk-serve and
 * asserted by the disk-boot topology test.  The HEAVY ATA-mount form is instead
 * "/pci/mac-io/ata-3/ata-disk@0:6", supplied at runtime via NS_M18_OFCI_BOOTPATH (set
 * in the heavy-ata-aim-addbus profile) so both consumers and the tests stay green.
 * WHY the HEAVY form is "ata-disk@0:6" (and NOT "disk@1", "@0", or ":0"):
 *
 * It is the string StartLib's GetStartupDevice reads (from the live-NameRegistry
 * "Devices:device-tree:chosen":"bootpath" property, into which the OF-CI /chosen
 * bootpath below is bridged) to pick the boot Drive-Queue entry (DQE) that the ROM
 * boot loop then mounts.  Reverse-engineered from StartLib.pef (Parcels.src),
 * predicate 0x5b90; on our disk the boot DQE is drive 8 / dQRefNum -54.  The
 * predicate has THREE gates — the bootpath must satisfy ALL of them, or it returns
 * -56 (nsvErr) and the ROM boot-device loop rejects the drive and spins (#314 park):
 *
 *  (1) NAME WALK (resolver +0x4bb0): descends the LIVE NameRegistry one path
 *      component at a time, strcmp-matching each component against that node's
 *      "name" property.  The ROM ATA family expert (0x501cd6e0) UNCONDITIONALLY
 *      creates the disk driver's node named "ata-disk" (never "disk@N"; atapi ->
 *      "atapi-disk"), so the TERMINAL must be "ata-disk".  Ancestors are name-only
 *      ("/pci/mac-io/ata-3", not "/pci@f2000000/mac-io@c/ata-3@20000") because our
 *      OF-CI ancestor nodes' `reg` values don't decode to the canonical @unit-
 *      addresses, so an @-addr on an ancestor fails its name+reg match and breaks
 *      the walk; a bare name matches on "name" alone.  (Faithful TODO: fix the
 *      ancestor regs so the full canonical path resolves.)
 *
 *  (2) DEVICE-ADDRESS compare (0x31e4): compares the bootpath's parsed @unit
 *      (predicate stack P[0x138]) against the DQE-materialized device address
 *      (P[0x1d4]) — which for interface "ata " is hard-wired to {0,0} REGARDLESS of
 *      physical unit.  So the terminal needs "@0" (parses to {0,0}).
 *      ★ NON-OBVIOUS: setup 0x51d8 only REACHES the @unit parser if the bootpath
 *      contains a ':' (it does strrchr(':') at +0x5290 and branches PAST the entire
 *      @-parse when there is none).  So a ':' is MANDATORY just to make P[0x138] get
 *      populated at all; without any ':' it stays at its {-1,-1} init sentinel and
 *      gate (2) mismatches even though "@0" is present.
 *
 *  (3) PARTITION compare (strict branch +0x5c5c): because the bootpath carries a
 *      numeric partition, P[0x148] (bootpath ":N") != -1 and the DQE's partition
 *      P[0x1e4] != -1, so the predicate takes the STRICT branch, which — on top of
 *      (1) and (2) — requires P[0x148] == P[0x1e4].  For this disk the DQE
 *      materializer (0x59e8) yields partition 6: the boot HFS volume's Apple-
 *      Partition-Map index (APM: pmap #1 = the map, #2..#5 = driver partitions,
 *      #6 = first Apple_HFS).  So the partition MUST be ":6".
 *      → ":0" makes gate (2) pass (the ':' triggers the @0 parse -> {0,0}) but FAILS
 *        gate (3): 0 != 6 -> reject.  ":6" is the DQE's OWN partition, so it is a
 *        faithful match, not a magic constant.  (There is also a "lenient" path: a
 *        special partition string keeps P[0x148]==-1 and takes the +0x5c1c branch
 *        that skips gate (3); the strict ":6" match is the faithful choice.)
 *
 * Net: "ata-disk@0:6" = driver node name + ATA {0,0} sub-address + boot HFS partition.
 * (The ":6" is disk-specific = the Apple_HFS partition's APM index; a bootable disk
 * whose HFS is at another index needs its own ":N" — dynamic-partition TODO.)
 * STATUS (#314 s418): the HEAVY form crosses GetStartupDevice (ROM predicate 0x50003a8e
 * ACCEPTs drive 8) and the boot reads+validates the boot blocks ('LK'); the mount
 * (_MountVol / VCB) is a further downstream gate not yet crossed (needs a bootable
 * disk).  Full disasm trail: docs/newworld-boot/GETSTARTUPDEVICE-BOOTPATH.md. */
static const char BOOTPATH_DISK[] = "/pci@f2000000/mac-io@c/ata-3@20000/disk@1";

/* ---- World A byte-stream disk serve (#194) -------------------------------
 * The NewWorld Trampoline loads its boot/System bytes off the boot volume via
 * the IEEE-1275 byte-stream client interface: open(path) -> ihandle, then
 * seek(ihandle, pos.hi, pos.lo) + read(ihandle, buf, len). Measured on HEAVY
 * (2026-07-06): the Trampoline open()s the selected disk, read()s 0x200 bytes at offset 0,
 * and — because the stub returned 0 — gives up (close/exit/quiesce) and never
 * loads the System, so NameRegistryLib never publishes and the boot parks.
 *
 * Under NS_M18_DISK_SERVE (same gate as the read-blocks serve), we serve REAL
 * host-volume bytes into the guest buffer at the instance's byte cursor. FORGE
 * LINE (bright): host owns ONLY the block transport — we move real bytes off the
 * backing volume the guest's OF asked for; the guest's own Trampoline/CFM parses
 * HFS, builds the +0x1c list, publishes NRLib. We never write guest CFM/NR state.
 * Default OFF => the read/seek handlers are byte-identical to the historical
 * benign stub (only the cached getenv is added). */
static int disk_serve_on(void)
{
	static int cached = -1;
	if (cached < 0) {
		cached = MachineDiskServeEnabled() ? 1 : 0;
	}
	return cached;
}
static const char *disk_iso_path(void)
{
	return MachineDiskIsoPathRaw();
}
/* Is this node the OF-served boot volume? Only a disk node matches; cdrom@0
 * ("cdrom") and every other node do not. */
static bool node_is_bootdisk(const struct of_node *n)
{
	return n && n->name && strncmp(n->name, "disk", 4) == 0;
}
/* Read `len` bytes from the backing volume at absolute byte `offset` into `dst`
 * (a host pointer — the shim already translated the guest buffer cell). Returns
 * bytes read (0 on open/seek failure). Pure host stdio. */
static uint32_t disk_serve_bytes(uint64_t offset, uint32_t len, void *dst)
{
	if (!dst || len == 0) return 0;
	const char *path = disk_iso_path();
	if (!path) {
		/* The medium determines the guest System.  Never substitute the historical
		 * 9.2.1 developer path: doing so turns an incomplete profile into a plausible
		 * but incorrectly paired boot instead of a visible configuration failure. */
		fprintf(stderr, "[DISK-MEDIA-MISSING] NS_M18_DISK_ISO is required; "
		        "no default NewWorld boot medium is selected\n");
		return 0;
	}
	if (offset > (uint64_t)INT64_MAX) return 0;
	FILE *f = fopen(path, "rb");
	if (!f) {
		fprintf(stderr, "[DISK-SERVE-FAIL] cannot open host volume '%s'\n", path);
		return 0;
	}
	uint32_t got = 0;
	if (fseeko(f, (off_t)offset, SEEK_SET) == 0)
		got = (uint32_t)fread(dst, 1, len, f);
	fclose(f);
	return got;
}

/* L1 self-test (#194 World-A, gated NS_M18_DISK_SELFTEST) -- prove the byte-serve
 * transport streams REAL sectors at ARBITRARY offset, end to end, through the same
 * disk_serve_bytes() the OF read/seek handlers use. Asset-agnostic: it parses the
 * Apple Partition Map to LOCATE the Apple_HFS partition, then reaches its HFS MDB --
 * exactly the walk the guest's own HFS mount performs. Reads only (never writes guest
 * state); logs a single PASS/FAIL line. Runs once at context creation when the env is
 * set. This is L1's falsifiable gate; it does NOT enable any boot behavior. */
static void disk_serve_selftest(void)
{
#if NS_ENABLE_DIAGNOSTICS
	static int done = 0;
	if (done) return;
	done = 1;
	const char *e = getenv("NS_M18_DISK_SELFTEST");
	if (!(e && *e && strcmp(e, "0") != 0)) return;

	unsigned char blk[512];
	int ok = 1;
	/* block 0 = Driver Descriptor Record, sig 'ER' (0x4552) on any Apple disk. */
	uint32_t g0 = disk_serve_bytes(0, sizeof blk, blk);
	int er = (g0 >= 2 && blk[0] == 0x45 && blk[1] == 0x52);
	ok &= er;
	/* block 1 = first Apple Partition Map entry, sig 'PM' (0x504d). Walk the map to
	 * find the Apple_HFS partition start (pmPyPartStart, 512-byte units at +8 BE). */
	uint32_t hfs_start = 0;
	int pm_ok = 0;
	for (int i = 1; i < 64; i++) {
		if (disk_serve_bytes((uint64_t)i * 512, sizeof blk, blk) < 512) break;
		if (blk[0] != 0x50 || blk[1] != 0x4d) break;   /* 'PM' */
		pm_ok = 1;
		uint32_t start = ((uint32_t)blk[8] << 24) | ((uint32_t)blk[9] << 16)
		               | ((uint32_t)blk[10] << 8) | blk[11];
		const char *ptype = (const char *)&blk[48];
		if (strncmp(ptype, "Apple_HFS", 9) == 0) { hfs_start = start; break; }
	}
	ok &= pm_ok;
	/* HFS Master Directory Block at partition-start + 2 blocks, sig 'BD' (0x4244). */
	int bd = 0;
	if (hfs_start) {
		uint64_t mdb_off = (uint64_t)hfs_start * 512 + 0x400;
		if (disk_serve_bytes(mdb_off, sizeof blk, blk) >= 2)
			bd = (blk[0] == 0x42 && blk[1] == 0x44);
	}
	ok &= bd;
	fprintf(stderr,
	        "[DISK-SELFTEST] %s -- DDR 'ER'=%d APM 'PM'=%d Apple_HFS@blk=%u MDB 'BD'=%d vol='%s'\n",
	        ok ? "PASS" : "FAIL", er, pm_ok, hfs_start, bd,
	        disk_iso_path() ? disk_iso_path() : "<missing NS_M18_DISK_ISO>");
#endif
}

static of_ci_context *create_core99_impl(bool is_laptop, bool firmware_nvram, bool raw_nvram = false)
{
	const bool core99_g4 = MachineExperimentalCore99G4Enabled();
	of_ci_context *ctx = (of_ci_context *)calloc(1, sizeof(*ctx));
	ctx->next_phandle = 1; /* 0 reserved as OF_INVALID_PHANDLE */

	/* Per-context /memory reg blob: starts at the static template (base
	 * 0x10000000, size 0) so the standalone unit test sees the historical
	 * default; of_ci_set_memory_size() patches the size cell to the real
	 * RAMSize on the gated trampoline launch path. */
	memcpy(ctx->reg_memory, REG_MEMORY, 8);
	/* claim bump-allocator arena: default floor 16 MiB into guest RAM (above the
	 * loaded MacOS.elf image, which tops out ~0x211000), unbounded by default.
	 * of_ci_set_claim_arena() retargets it from the real RAMSize on launch. */
	ctx->claim_base = ctx->claim_next = 0x01000000u;
	ctx->shim_entry = TRAMP_SHIM_ENTRY;
	ctx->claim_limit = 0u;

	struct of_node *root = node_new(ctx, "");
	ctx->root = root;
	node_add_str(root, "name", "device-tree");
	node_add_str(root, "device_type", "bootrom");
	if (ofci_machine_id_props_on()) {
		if (is_laptop) {
			static const char kBookCompat[] = "PowerBook3,2\0MacRISC2\0MacRISC\0Power Macintosh";
			node_add_str(root, "model", "PowerBook3,2");
			node_add_prop(root, "compatible", kBookCompat, (int)sizeof(kBookCompat), false);
		} else {
			/* Faithful PowerMac3,1 machine identity (default-ON gate; see
			 * ofci_machine_id_props_on above). model = machine-id string;
			 * compatible = NULL-separated list machine-id\0family\0generic\0.
			 * The list has embedded NULs, so pass explicit length via
			 * node_add_prop (node_add_str would stop at the first NUL). */
			static const char kCompatList[] = "PowerMac3,1\0MacRISC2\0MacRISC\0Power Macintosh";
			node_add_str(root, "model", "PowerMac3,1");
			node_add_prop(root, "compatible", kCompatList, (int)sizeof(kCompatList), false);
		}
	} else {
		/* Opt-out (NS_M18_OFCI_MACHINE_ID=0): historical values, byte-identical to
		 * the pre-#212 tree. "Power Macintosh" is really the generic LAST entry of
		 * the real compatible list; kept here only for A/B parity / regression bisect. */
		node_add_str(root, "model", "Power Macintosh");
		node_add_str(root, "compatible", "MacRISC");
	}
	node_add_cells(root, "#address-cells", CELL_ONE, 4);
	/* #size-cells + clock-frequency: the real device-tree root carries both
	 * (PACKED-DEVICE-TREE-FORMAT.md must-haves). The OF->NR importer reads
	 * #address-cells/#size-cells to parse child `reg` tuples before descending;
	 * without #size-cells it loops on the root and never walks children
	 * (D2 #112 measured: GetChild 0x50044690 never fires). */
	node_add_cells(root, "#size-cells", CELL_ONE, 4);
	node_add_cells(root, "clock-frequency", CLOCK_FREQ_100MHZ, 4);

	/* Root AAPL,* debug props are DELIBERATELY ABSENT (not a #212 gap). MacOS.elf
	 * getprops `AAPL,debug`, `AAPL,writable-ROM-aperture`, `AAPL,cpu-id` at ph=1
	 * during early boot (of-audit demand confirms) and tolerates NOT-FOUND. We
	 * dumped MacOS.elf's own help text (2026-07-09, PR #211): `AAPL,debug` is a
	 * pure DEBUG bitfield -- its bits enable verbose device-tree prints, the
	 * Nanokernel debugger, "Allocate writable ROM aperture", halt-after-FCode,
	 * etc. `AAPL,writable-ROM-aperture` is only meaningful when that debug bit is
	 * set, and MacOS.elf can hit "boot failure - Cannot create new page table
	 * mapping ... for debugging aperture" down that path. So ABSENT is the
	 * FAITHFUL production-mode value: a real non-debug Mac boots with these unset.
	 * Serving them would ENABLE debug behavior / risk that boot failure -- worse
	 * than the honest gap. `AAPL,cpu-id` absent -> ROM falls back to PVR (which
	 * /cpus already serves). Full bit table + rationale: docs/newworld-boot/
	 * OF-CI-FIDELITY.md "AAPL,debug bit table". Issue #212. */

	/* --- OF-standard scaffolding nodes (NOT in CORE99 §3; build obligation) -- */
	struct of_node *chosen = node_add_child(root, node_new(ctx, "chosen"));
	node_add_str(chosen, "name", "chosen");
	/* S-B.1: real boot-device path when NS_M18_DISK_BOOTDEV is on (the disk@1 block
	 * node it names is attached under the ata node below); zero placeholder otherwise.
	 * NS_M18_OFCI_BOOTPATH overrides the default with the HEAVY ATA-mount "ata-disk@0:6"
	 * form the loaded OS's StartLib GetStartupDevice needs (see the BOOTPATH_DISK
	 * comment above for the three-gate rationale). */
	if (of_ci_ii_boot_disk_startlib_on()) {
		/* #2847 (ii) follow-up: the product bootpath names ata-3/ata-disk@0:6, a node the
		 * ROM ATA expert creates only for a real ATA disk.  On the .Disk HLE lane the
		 * ATA device has no medium (or is absent), so StartLib's GetStartupDevice matched
		 * no drive and the 68k boot-volume loop at 0x5000362c waited out its 25 s
		 * deadline.  Name the .Disk node instead.  (Plain terms: tell the ROM which disk
		 * to start from, so it stops waiting for the one that is not there.) */
		node_add_str(chosen, "bootpath", II_HLE_DISK_BOOTPATH);
		fprintf(stderr, "[II-DISK] OF /chosen bootpath '%s' (NS_II_BOOT_DISK_HLE StartLib "
		        "identity; NS_II_BOOT_DISK_STARTLIB=0 restores the profile bootpath)\n",
		        II_HLE_DISK_BOOTPATH);
	} else if (disk_bootdev_on()) {
		const char *bp = MachineOfciBootpathRaw();
		node_add_str(chosen, "bootpath", (bp && *bp) ? bp : BOOTPATH_DISK);
	} else
		node_add_cells(chosen, "bootpath", CELL_ZERO_PLACEHOLDER(), 4);

	struct of_node *aliases = node_add_child(root, node_new(ctx, "aliases"));
	node_add_str(aliases, "name", "aliases");

	struct of_node *options = node_add_child(root, node_new(ctx, "options"));
	node_add_str(options, "name", "options");

	struct of_node *rtas = node_add_child(root, node_new(ctx, "rtas"));
	node_add_str(rtas, "name", "rtas");
	node_add_str(rtas, "device_type", "rtas");

	struct of_node *cpus = node_add_child(root, node_new(ctx, "cpus"));
	node_add_str(cpus, "name", "cpus");
	node_add_cells(cpus, "#address-cells", CELL_ONE, 4);
	struct of_node *cpu0 = node_add_child(
		cpus, node_new(ctx, ns_cpu_model_of_node_name((uint32_t)PVR)));
	node_add_str(cpu0, "name", ns_cpu_model_of_name((uint32_t)PVR));
	node_add_str(cpu0, "device_type", "cpu");
	node_add_cells(cpu0, "reg", CELL_ZERO_PLACEHOLDER(), 4);

	/* PR #211 / issue #194 -- standard OF /cpus CPU-node properties. See
	 * ofci_cpu_props_on() above for WHY (audit-measured NOT-FOUND cluster).
	 *
	 * WHY THESE VALUES: sourced from the emulator's own machine descriptors and
	 * the in-repo classic device-tree builder -- NOT invented:
	 *   - clock/bus/timebase-frequency + cpu-version come DIRECTLY from the same
	 *     PVR / CPUClockSpeed / BusClockSpeed / TimebaseSpeed globals that
	 *     Unix/main_unix.cpp initialises (PVR=0x000c0000 = 7400/G4 w/ AltiVec;
	 *     CPU=900 MHz, Bus=100 MHz, Timebase=25 MHz by default; cpuclock pref overrides CPU only)
	 *     and that name_registry.cpp already publishes into the classic NR device
	 *     tree. This guarantees the OF-CI /cpus node is byte-consistent with the
	 *     CPU we emulate -- a MISMATCHED cpu-version/timebase would be worse than
	 *     an absent one (miscalibrated Microseconds/DelayFor), so we mirror the
	 *     real emulated values rather than a hand-picked constant.
	 *   - cache / tlb geometry are the architectural MPC7400 (G4) figures, taken
	 *     verbatim from name_registry.cpp's PVR>>16==12 branch: L1 I+D = 32 KiB,
	 *     8-way / 128 sets, 32-byte block; unified TLB = 128 entries, 2-way /
	 *     64 sets. cache-line-size == cache-block-size == 32 on the 7400 (the
	 *     hardware coherence granule equals the software block). IEEE-1275 +
	 *     Apple OF supplement: all are single 32-bit big-endian cells.
	 *   - reservation-granule-size = 32: the 7400 lwarx/stwcx. reservation granule
	 *     is one cache line (32 bytes) -- an architectural fact, low-risk.
	 *
	 * ALTERNATIVES considered: (a) a QEMU/OpenBIOS /cpus dump -- rejected as the
	 * VALUE source because OpenBIOS is OF-infidel and reports QEMU's emulated
	 * clocks/PVR, not ours (it is useful only to cross-check the property NAME set
	 * and cell format, which IEEE-1275 already pins). (b) also publishing the root
	 * AAPL,* props and fleshing out /rtas (audit items 2-3) -- deliberately SKIPPED:
	 * there is no faithful in-repo or oracle source for AAPL,cpu-id /
	 * AAPL,writable-ROM-aperture / rtas-size on THIS machine, and Mac OS 9 does not
	 * consume RTAS; leaving them absent is more honest than forging a wrong value.
	 *
	 * DEPENDENCIES/BLOCKERS: none. This is a self-contained device-tree fidelity
	 * fix -- it neither depends on nor unblocks the #201 accl / #194 disk substrate
	 * work; it simply makes the OF foundation correct. Runtime-valued cells use
	 * node_add_cell32 (owned BE blob) so a cpuclock-pref override is honoured. */
	if (ofci_cpu_props_on()) {
		node_add_cell32(cpu0, "clock-frequency",    (uint32)CPUClockSpeed);
		node_add_cell32(cpu0, "bus-frequency",      (uint32)BusClockSpeed);
		node_add_cell32(cpu0, "timebase-frequency", (uint32)TimebaseSpeed);
		node_add_cell32(cpu0, "cpu-version",        (uint32)PVR);
		/* MPC7400 L1 data cache: 32 KiB, 8-way, 128 sets, 32-byte block/line. */
		node_add_cell32(cpu0, "d-cache-size",       0x8000);
		node_add_cell32(cpu0, "d-cache-sets",       128);
		node_add_cell32(cpu0, "d-cache-block-size", 32);
		node_add_cell32(cpu0, "d-cache-line-size",  32);
		/* MPC7400 L1 instruction cache: identical geometry. */
		node_add_cell32(cpu0, "i-cache-size",       0x8000);
		node_add_cell32(cpu0, "i-cache-sets",       128);
		node_add_cell32(cpu0, "i-cache-block-size", 32);
		node_add_cell32(cpu0, "i-cache-line-size",  32);
		/* MPC7400 unified TLB: 128 entries, 2-way, 64 sets. */
		node_add_cell32(cpu0, "tlb-size",           128);
		node_add_cell32(cpu0, "tlb-sets",           64);
		/* lwarx/stwcx. reservation granule = one 32-byte cache line. */
		node_add_cell32(cpu0, "reservation-granule-size", 32);
	}
	if (core99_g4)
		node_add_str(cpu0, "state", "running");

	/* l2-cache node (#212, CLOSED 2026-07-11 -- was DEFERRED, now sourced).
	 *
	 * STRUCTURE: real Apple/PowerMac Open Firmware represents the L2 cache as a
	 * SINGLE node, a direct child of the /cpus CPU node -- NOT a doubly-nested
	 * l2-cache/l2-cache pair (our prior shape, never confirmed against any source).
	 * Source: Linux kernel `drivers/of/base.c`, `of_find_next_cache_node()` --
	 * explicit upstream comment: "OF on pmac has nodes instead of properties named
	 * l2-cache beneath CPU nodes"; the walker finds it as a single `device_type=
	 * "cache"` child of the cpu node, never phandle-chained or self-nested. This is
	 * a statement about the general real-Apple/pmac OF convention, not a
	 * machine-specific guess.
	 *
	 * SIZE: 1 MiB (0x100000), sourced from (a) a stock PowerMac3,3 (same "Graphite"
	 * G4-desktop chassis generation, stock 7400 CPU) dmesg -- "1MB backside cache"
	 * -- and (b) Apple's own published tech specs, which list 1 MiB backside L2 for
	 * EVERY PowerMac3,1 ("Power Mac G4 AGP Graphics") speed grade (350/400/450/
	 * 500MHz) -- i.e. unlike CPU clock, L2 size did not vary by SKU on this model
	 * line, so our emulator's non-matching clock speed (100MHz default) does not
	 * make this an arbitrary SKU pick. (A genuine PowerMac3,1 dmesg was also found,
	 * but that unit had a third-party CPU upgrade card -- its cache numbers were
	 * discarded as non-stock.) d-cache-size and i-cache-size both carry the same
	 * value: the ROM's generic cache-node reader queries both split names even for
	 * a unified cache (cache-unified=1, unchanged from before), matching common
	 * real-firmware convention of reporting the same total under both names for a
	 * unified L2.
	 *   LINE-SIZE/SETS (added #212, 2026-07-12): now SOURCED from the TIER-0 raw
	 * `ofctl -p` dump of a genuine PowerMac3,1 (oracle-corpus/of-devicetree-
	 * powermac31-ofctl.json, /cpus/PowerPC,G4@0/l2-cache node), which MEASURES
	 * d/i-cache-line-size=0x40 (64B) and d/i-cache-sets=0x2000 (8192) on the real
	 * 1 MiB backside L2 (0x2000 sets * 2-way * 0x40 line = 0x100000, self-consistent
	 * with the 1 MiB d/i-cache-size above). These were the two of-audit COMPLETENESS
	 * gaps the ROM's cache-node reader getprops on this node (d-cache-line-size /
	 * i-cache-line-size). The earlier "no citation found" note predated the TIER-0
	 * dump landing (2026-07-11, #213); with an exact-machine raw-OF measurement these
	 * are now faithful, not forged. NOT matcher keys (device_type/compatible/name/reg),
	 * so zero #201 parcel-attach side effect. */
	struct of_node *l2 = node_add_child(cpu0, node_new(ctx, "l2-cache"));
	node_add_str(l2, "name", "l2-cache");
	node_add_str(l2, "device_type", "cache");
	node_add_cells(l2, "cache-unified", CELL_ONE, 4);
	node_add_cell32(l2, "d-cache-size", 0x100000);
	node_add_cell32(l2, "i-cache-size", 0x100000);
	node_add_cell32(l2, "d-cache-line-size", 0x40);
	node_add_cell32(l2, "i-cache-line-size", 0x40);
	node_add_cell32(l2, "d-cache-sets", 0x2000);
	node_add_cell32(l2, "i-cache-sets", 0x2000);

	struct of_node *rom = node_add_child(root, node_new(ctx, "rom"));
	node_add_str(rom, "name", "rom");
	/* /rom carries NO device_type -- REVERTED 2026-07-11 (#235 Track-2, faithfulness
	 * regression fix). The earlier #212/#213 triage ADDED device_type="rom" to silence an
	 * of-audit NOT-FOUND, reasoning it was "internal-convention alignment". The TIER-0 raw
	 * `ofctl -p` dump of a genuine PowerMac3,1 (oracle-corpus/of-devicetree-powermac31-
	 * ofctl.json, /rom node) MEASURES that the real /rom@ff800000 serves ONLY
	 * #address-cells + name + ranges + reg -- and NO device_type. So the NOT-FOUND we were
	 * silencing was the FAITHFUL answer; the added property was the regression. Removed.
	 *   The real /rom also carries #address-cells=1, ranges=ff800000/00800000/ff800000 and
	 * reg=ff800000/00000000. We deliberately DO NOT copy those: they encode the real
	 * machine's ROM aperture at 0xff800000, but our HEAVY tree places the ROM image at
	 * 0x50000000 (see REG_ROM / AAPL,ROM). Serving the real 0xff800000 addresses here would
	 * be a real-HW value inconsistent with our own layout -- the same class as the
	 * deliberate /memory@0 reg base divergence -- and the ROM never getprops these on /rom
	 * (of-audit demand = 0 hits), so adding them buys nothing and risks an inconsistency.
	 *   /rom/macos is left without a device_type too: the raw dump confirms real
	 * /rom@ff800000/macos has ONLY name -- a data-carrier child, not an IEEE-1275 device. */
	struct of_node *macos = node_add_child(rom, node_new(ctx, "macos"));
	node_add_str(macos, "name", "macos");
	/* AAPL,toolbox-parcels = (rom_virt, size), two BE cells; points at the
	 * per-context tb_parcels blob so of_ci_set_toolbox_parcels() can publish the
	 * staged ROM-image base on the gated launch path. Default (0,0) for the unit
	 * test (no image staged). The BootScript reads this to find the 4MB Mac OS ROM
	 * image, then reads ConfigInfo at image+0x30D000 to derive NanoKernelEntry. */
	node_add_cells(macos, "AAPL,toolbox-parcels", ctx->tb_parcels, 8);

	/* /openprom supports-bootinfo: the CHRP BootScript advertises bootinfo support
	 * here; the Trampoline probes it. Empty (zero-length) property — presence is
	 * the signal. */
	struct of_node *openprom = node_add_child(root, node_new(ctx, "openprom"));
	node_add_str(openprom, "name", "openprom");
	node_add_prop(openprom, "supports-bootinfo", "", 0, false);

	/* --- CORE99 §3 hardware nodes ----------------------------------------- */
	struct of_node *memory = node_add_child(root, node_new(ctx, "memory@0"));
	node_add_str(memory, "name", "memory");
	node_add_str(memory, "device_type", "memory");
	node_add_cells(memory, "reg", ctx->reg_memory, 8);

	struct of_node *aaplrom = node_add_child(root, node_new(ctx, "AAPL,ROM"));
	node_add_str(aaplrom, "name", "AAPL,ROM");
	node_add_str(aaplrom, "device_type", "rom");
	node_add_cells(aaplrom, "reg", REG_ROM, 8);

	struct of_node *pci = node_add_child(root, node_new(ctx, "pci@f2000000"));
	node_add_str(pci, "name", "pci");
	node_add_str(pci, "device_type", "pci");
	node_add_cells(pci, "reg", REG_PCI, sizeof(REG_PCI));
	/* #212/#235 Track-2 fidelity carrier (NS_M18_OFCI_COMPAT, default-ON since 2026-07-12): UniNorth
	 * PCI-host compatible — Parcelfile L150 (a=uni-north b=pci) attaches
	 * pef,AAPL,MacOS,PowerPC,prepare (UniNorth_PCICyclesLib). Cross-machine confirmed
	 * faithful (real PowerMac3,1 dump + independent PowerBook6,4 capture, #234) but
	 * NOT a #201 lever — #201 closed via the unrelated #80 heap-init patch (PR
	 * #251/#252). See ofci_compat_pilot_on() header for the full rule/set. */
	if (ofci_compat_pilot_on())
		node_add_str(pci, "compatible", "uni-north");
	/* model="AAPL,UniNorth" (#212 fidelity, added 2026-07-12): the TIER-0 raw `ofctl -p`
	 * PowerMac3,1 dump (oracle-corpus/of-devicetree-powermac31-ofctl.json, /pci@f2000000)
	 * MEASURES model=AAPL,UniNorth on this node (alongside compatible=uni-north). Pure
	 * node-identity fidelity: `model` is NOT one of the ROM prop-parcel matcher keys
	 * (device_type/compatible/name/reg), so this cannot drive any parcel attach or the
	 * crashy driver-CFM-load path -- zero #201 side effect. Bundled under the same
	 * NS_M18_OFCI_COMPAT gate as the uni-north compatible carrier for clean A/B parity. */
	if (ofci_compat_pilot_on())
		node_add_str(pci, "model", "AAPL,UniNorth");
	/* #328 PCI scan substrate Package 2 (NS_M18_PCI_SCAN): see ofci_pci_scan_on()
	 * for the full WHY, the #address-cells 2->3 risk analysis, and the ranges/
	 * bus-range/identity value sourcing. Gate-off publishes exactly the
	 * pre-existing #address-cells=2 with no bus-range/ranges/#size-cells/
	 * identity cells -- byte-identical default boot. */
	const bool pci_scan_on = ofci_pci_scan_on();
	node_add_cells(pci, "#address-cells", pci_scan_on ? CELL_THREE : CELL_TWO, 4);
	if (pci_scan_on) {
		node_add_cells(pci, "#size-cells", CELL_TWO, 4);
		/* bus-range = <0 0>: MEASURED, not a placeholder range -- every real
		 * pci@f2000000-class node in the oracle corpus (lines 547/764/1549 of
		 * of-devicetree-powerbook6-4-ioreg.txt) reports exactly this value, a
		 * single-bus host bridge, never a 0..0xff placeholder span. */
		node_add_cells(pci, "bus-range", BUS_RANGE_0_0, 8);
		node_add_cells(pci, "ranges", RANGES_PCI_2WIN, 48);
		node_add_cell32(pci, "class-code", 0x00060000);
		node_add_cell32(pci, "vendor-id", 0x106b);
		node_add_cell32(pci, "device-id", 0x1f);
		/* AAPL,bus-id (Expert-predicate RE addendum): the oracle corpus carries
		 * this cell only on multi-instance FUNCTION nodes as a controller/bus
		 * INDEX (ata-3@20000=0, usb@1A=3 -- of-devicetree-powerbook6-4-ioreg.txt
		 * lines 1351/1411/1587), never on the pci@f2000000 HOST BRIDGE node
		 * itself in any corpus file. Since there is no oracle-measured value at
		 * this exact node, per the addendum's documented fallback: cell32(0) --
		 * bus index 0, coherent with bus-range=<0 0> (our one and only bus). */
		node_add_cell32(pci, "AAPL,bus-id", 0);
		fprintf(stderr, "[OFCI] /pci@f2000000: PCI scan substrate identity "
		        "(#address-cells=3 #size-cells=2 bus-range=<0 0> ranges=<2-window "
		        "48B> class-code=0x00060000 vendor-id=0x106b device-id=0x1f "
		        "AAPL,bus-id=0) [NS_M18_PCI_SCAN]\n");
	}

	struct of_node *macio = node_add_child(pci, node_new(ctx, "mac-io@c"));
	node_add_str(macio, "name", "mac-io");
	node_add_str(macio, "device_type", "mac-io");
	/* compatible="Keylargo" (capital K, #212/#213, 2026-07-11): a real PowerMac3,1
	 * (oracle-corpus/of-devicetree-powermac31-sysinfo.json) reports this bridge node's
	 * own compatible as "Keylargo" -- the ONLY capitalized compatible value anywhere in
	 * that ~6257-line real-hardware capture (uni-north/gmac/nvram,flash/keywest-i2c/
	 * chrp,es* are all lowercase there, matching what we already serve for them) --
	 * strong evidence this is a genuine real-hardware quirk, not the source tool's own
	 * display formatting. NOT protected by the #201 Parcelfile matcher: only the literal
	 * "keylargo-ata" (the ata@ child's compatible, below) is a Parcelfile `a=` match
	 * target; plain "keylargo" never is, so this rename cannot affect the #201
	 * device-matched PREPARE lever. */
	node_add_str(macio, "compatible", "Keylargo");
	/* model="AAPL,Keylargo" (#212 fidelity, added 2026-07-12): the TIER-0 raw `ofctl -p`
	 * PowerMac3,1 dump (oracle-corpus/of-devicetree-powermac31-ofctl.json,
	 * /pci@f2000000/mac-io@c) MEASURES model=AAPL,Keylargo on the KeyLargo bridge node
	 * (alongside compatible=Keylargo). Same rationale as the pci model above: `model` is
	 * NOT a matcher key, so pure identity fidelity with zero parcel-attach/#201 effect.
	 * Gated under NS_M18_OFCI_COMPAT for A/B parity with the other #212 carrier fidelity. */
	if (ofci_compat_pilot_on())
		node_add_str(macio, "model", "AAPL,Keylargo");
	node_add_cells(macio, "reg", REG_MACIO, 8);
	/* mac-io #address-cells/#size-cells (1/1): the ROM DT-walker getprops these to
	 * parse the child reg tuples (escc/via-cuda/ata/interrupt-controller, each an
	 * 8-byte <1 addr cell, 1 size cell> reg) before descending. Closes the 2 HIGH
	 * of-audit COMPLETENESS gaps. See ofci_macio_cells_on() for full rationale +
	 * value source (PR #211, #212, #194). Gated default-on; NewWorld-only in practice. */
	if (ofci_macio_cells_on()) {
		node_add_cells(macio, "#address-cells", CELL_ONE, 4);
		node_add_cells(macio, "#size-cells", CELL_ONE, 4);
	}
	/* #324: AAPL,address on the mac-io bridge node ITSELF. The post-$76-gate boot
	 * parks in a Name-Registry property search keyed ("name"/"mac-io") ->
	 * "AAPL,address" whose target is ABSENT from the walked property list (measured:
	 * NS_PROBE_68K=0x50042152, a 56,433-sample terminal tail pinned to that one key
	 * buffer; the H1a producer gap -- see
	 * docs/archive/2026-07/planning/newsheep/2026-07-23-324-memmgr-spin-recon.md). On real Mac OS 9
	 * the OS's own mapping step stamps AAPL,address into the NameRegistry at boot
	 * (OS X ioreg dumps show assigned-addresses/ranges only -- AAPL,address is the
	 * OS-added mapped base, not an OF-authored prop); our machine layer replaces that
	 * step, so we pre-author it, same #281 convention as the openpic/escc/via-cuda/ata
	 * leaves: the OF-assigned virtual register base = the reg base on our V=P MMIO
	 * map. DEFAULT-ON for NewWorld since #338 (opt-out NS_M18_OFCI_MACIO_ADDR=0): the A/B
	 * validated it — a default boot reaches Finder with it on, and does NOT without it. */
	if (MachineFrontierGate("NS_M18_OFCI_MACIO_ADDR"))
		node_add_cells(macio, "AAPL,address", MACIO_ADDR, 4);

	struct of_node *pic = node_add_child(macio, node_new(ctx, "interrupt-controller@40000"));
	node_add_str(pic, "name", "interrupt-controller");
	node_add_str(pic, "device_type", "open-pic");
	node_add_str(pic, "compatible", "chrp,open-pic");
	node_add_cells(pic, "reg", REG_OPENPIC8, 8);          /* base+size (#112 S2) */
	node_add_cells(pic, "AAPL,address", OPENPIC_ADDR, 4); /* logical OpenPIC base */
	/* presence flag = "I am the interrupt controller" (DEVICE-TREE-CONTRACT A.1). */
	node_add_prop(pic, "interrupt-controller", "", 0, false);
	/* #284: open-pic is a TWO-cell domain {source#, sense}. An earlier change set this
	 * to 1 ("NewWorld OpenPIC is a 1-cell domain") -- that is REFUTED by the
	 * PowerMac3,1 ofctl reference (#interrupt-cells = 00000002) and by every real
	 * KeyLargo `interrupts` tuple, which is 2 cells wide. Serving 1 tells the ROM's
	 * interrupt-controller driver to parse our children's tuples half a cell at a
	 * time; it cannot build the vector/mask table, so it never programs the PIC --
	 * which is why source 0x19 raises 3561x/boot (59.35 Hz, a REAL guest-driven tick)
	 * into an ivpr=MASKED, idr=0, ctpr=15 controller with reads=0 writes=0.
	 * Gate NS_M18_OFCI_IC_CELLS2 (default-OFF) for the A/B. */
	if (ofci_ic_cells2_on()) {
		node_add_cells(pic, "#interrupt-cells", CELL_TWO_IC, 4);
		node_add_cells(pic, "#address-cells",   CELL_ZERO_IC, 4);  /* real: 0 */
	} else {
		node_add_cells(pic, "#interrupt-cells", CELL_ONE, 4);
	}
	/* Real interrupt-map: identity-nexus rows {child-src#, PIC-phandle, parent-src#},
	 * built at runtime (the PIC phandle is dynamically assigned). The level grouping
	 * that yields VectorMaskTable is computed harvest-side from these source #s.
	 * Kept flagged NON-FINAL per the S2a Q-S2a.3 marker (unit-test discriminator);
	 * the CONTENT is now real (was 28 zero bytes). */
	{
		static const uint32_t MAP_SRCS[] =
		    {0x19,0x25,0x24,0x0d,0x0e,0x1c,0x1d,0x1b,0x2f};
		static const uint32_t AWACS_SRCS[] = {0x18, 0x09, 0x0a};
		/* Keep the established first seven rows byte-identical on Desktop.
		 * Laptop adds extint-gpio1 (0x2f) for via-pmu external interrupts. */
		const int base_rows = MachineAtiAgpTopologyEnabled()
		    ? 8
		    : (ofci_display_device_on() ? 7 : 6);
		const int core_rows = base_rows + (is_laptop ? 1 : 0);
		const int awacs_rows = MachineDevAwacsEnabled() ? 3 : 0;
		const int nrows = core_rows + awacs_rows;
		/* #284: a row is {child-unit..., child-irq..., parent-phandle, parent-irq...}.
		 * The irq spec is #interrupt-cells wide -- so with the real 2-cell domain a row
		 * is {src,sense, phandle, src,sense} = 5 cells = 20 bytes, not 3 cells / 12.
		 * Serving 12-byte rows against a 2-cell domain is exactly the misparse that
		 * leaves the ROM unable to build its vector/mask table. Sense=1 (LEVEL) for
		 * every device line -- real-KeyLargo measured; see IRQ_CUDA2. */
		const int ncell = ofci_ic_cells2_on() ? 5 : 3;
		const int rowsz = ncell * 4;
		uint8_t *map = (uint8_t *)malloc((size_t)nrows * rowsz);
		for (int i = 0; i < nrows; i++) {
			uint32_t s;
			uint32_t sense = 1u;
			if (i < base_rows) {
				s = MAP_SRCS[i];
			} else if (i < core_rows) {
				s = 0x2fu;
			} else {
				s = AWACS_SRCS[i - core_rows];
				sense = (s == 0x18u) ? 1u : 0u;
			}
			uint32_t ph = pic->phandle;
			uint8_t *r = map + i * rowsz;
			int k = 0;
			#define PUT(v) do { uint32_t _v=(v); r[k++]=(uint8_t)(_v>>24); r[k++]=(uint8_t)(_v>>16); \
			                    r[k++]=(uint8_t)(_v>>8); r[k++]=(uint8_t)_v; } while (0)
			PUT(s);                                   /* child  source #   */
			if (ncell == 5) PUT(sense);               /* child  sense      */
			PUT(ph);                                  /* parent phandle    */
			PUT(s);                                   /* parent source #   */
			if (ncell == 5) PUT(sense);               /* parent sense      */
			#undef PUT
		}
		node_add_prop(pic, "interrupt-map", map, nrows * rowsz, true);
		struct of_prop *mp = pic->props;
		while (mp && mp->next) mp = mp->next;     /* the just-appended interrupt-map */
		if (mp) mp->owned = true;                 /* free the malloc'd blob on teardown */
		node_add_prop(pic, "interrupt-map-mask", IRQMASK_REAL, sizeof(IRQMASK_REAL), true);
	}

	const bool escc_topology = ofci_escc_topology_on() != 0;
	struct of_node *escc = node_add_child(macio,
		node_new(ctx, escc_topology ? "escc-legacy@12000" : "escc@12000"));
	node_add_str(escc, "name", escc_topology ? "escc-legacy" : "escc");
	node_add_str(escc, "device_type", escc_topology ? "escc-legacy" : "escc");
	if (escc_topology) {
		node_add_str(escc, "compatible", "chrp,es1");
		node_add_prop(escc, "built-in", "", 0, false);
		node_add_cells(escc, "#address-cells", CELL_ONE, 4);
		node_add_prop(escc, "ranges", "", 0, false);
	}
	node_add_cells(escc, "reg", REG_ESCC, 8);
	if (!escc_topology && ofci_aapl_interrupts_on() && ofci_ic_cells2_on())   /* #284: {src,sense} pairs -- see IRQ_CUDA2 */
		node_add_cells(escc, "AAPL,interrupts", IRQ_ESCC2, 16);
	else if (!escc_topology && ofci_aapl_interrupts_on())
		node_add_cells(escc, "AAPL,interrupts", IRQ_ESCC, 8);   /* ch-A 0x25, ch-B 0x24 */
	if (!escc_topology && ofci_interrupts_on() && ofci_ic_cells2_on())   /* #288: the STANDARD name */
		node_add_cells(escc, "interrupts", IRQ_ESCC2, 16);
	node_add_cell32(escc, "interrupt-parent", pic->phandle);
	if (escc_topology) {
		/* Faithful identities + only the interrupt lines this emulator wires.
		 * No DBDMA reg/interrupt tuples are claimed. */
		struct of_node *cha = node_add_child(escc, node_new(ctx, "ch-a@12004"));
		node_add_str(cha, "name", "ch-a");
		node_add_str(cha, "device_type", "serial");
		node_add_str(cha, "compatible", "chrp,es4");
		node_add_prop(cha, "built-in", "", 0, false);
		if (ofci_interrupts_on() && ofci_ic_cells2_on())
			node_add_cells(cha, "interrupts", IRQ_ESCC_A2, sizeof(IRQ_ESCC_A2));
		node_add_cell32(cha, "interrupt-parent", pic->phandle);

		struct of_node *chb = node_add_child(escc, node_new(ctx, "ch-b@12000"));
		node_add_str(chb, "name", "ch-b");
		node_add_str(chb, "device_type", "serial");
		node_add_str(chb, "compatible", "chrp,es5");
		node_add_prop(chb, "built-in", "", 0, false);
		if (ofci_interrupts_on() && ofci_ic_cells2_on())
			node_add_cells(chb, "interrupts", IRQ_ESCC_B2, sizeof(IRQ_ESCC_B2));
		node_add_cell32(chb, "interrupt-parent", pic->phandle);
	}
	/* #281: the Trampoline's machine-description walker getproplens AAPL,address on
	 * the escc + via-cuda nodes (measured NOT-FOUND). Same property/convention we
	 * already serve on the OpenPIC node: the device's OF-assigned virtual register
	 * base, which on our V=P MMIO map is its own reg base. Gated with the ADB surface
	 * under NS_M18_OFCI_ADB so the whole #281 producer-input change A/Bs as one. */
	if (ofci_adb_on())
		node_add_cells(escc, "AAPL,address", ESCC_ADDR, 4);   /* 0xF3012000 */

	struct of_node *gpio = NULL;
	if (is_laptop) {
		gpio = node_add_child(macio, node_new(ctx, "gpio@50"));
		node_add_str(gpio, "name", "gpio");
		node_add_str(gpio, "device_type", "gpio");
		node_add_str(gpio, "compatible", "mac-io-gpio");
		node_add_cells(gpio, "reg", REG_GPIO, 8);
		node_add_cells(gpio, "AAPL,address", GPIO_ADDR, 4);
		node_add_cells(gpio, "#address-cells", CELL_ONE, 4);
		node_add_cells(gpio, "#size-cells", CELL_ZERO_PLACEHOLDER(), 4);
		node_add_prop(gpio, "built-in", "", 0, false);

		struct of_node *ext1 = node_add_child(gpio, node_new(ctx, "extint-gpio1@9"));
		node_add_str(ext1, "name", "extint-gpio1");
		node_add_str(ext1, "device_type", "extint-gpio1");
		{
			static const char kGpio1Compat[] = "keywest-gpio1\0gpio";
			node_add_prop(ext1, "compatible", kGpio1Compat, (int)sizeof(kGpio1Compat), false);
		}
		node_add_cells(ext1, "reg", REG_GPIO1, 4);
		node_add_cells(ext1, "AAPL,address", GPIO1_ADDR, 4);
		node_add_cells(ext1, "AAPL,interrupt-priorities", CELL_ONE, 4);
		if (ofci_aapl_interrupts_on() && ofci_ic_cells2_on())
			node_add_cells(ext1, "AAPL,interrupts", IRQ_EXTINT_GPIO1_2, 8);
		if (ofci_interrupts_on() && ofci_ic_cells2_on())
			node_add_cells(ext1, "interrupts", IRQ_EXTINT_GPIO1_2, 8);
		node_add_cell32(ext1, "interrupt-parent", pic->phandle);
		node_add_prop(ext1, "built-in", "", 0, false);

		struct of_node *pmu = node_add_child(macio, node_new(ctx, "via-pmu@16000"));
		node_add_str(pmu, "name", "via-pmu");
		node_add_str(pmu, "device_type", "via-pmu");
		if (ofci_compat_pilot_on())
			node_add_str(pmu, "compatible", "pmu");
		node_add_cells(pmu, "reg", REG_VIACUDA, 8);
		node_add_cells(pmu, "pmu-version", PMU_VERSION_KL, 4);
		node_add_cells(pmu, "#address-cells", CELL_ONE, 4);
		node_add_cells(pmu, "#size-cells", CELL_ZERO_PLACEHOLDER(), 4);
		if (ofci_aapl_interrupts_on() && ofci_ic_cells2_on())
			node_add_cells(pmu, "AAPL,interrupts", IRQ_CUDA2, 8);
		else if (ofci_aapl_interrupts_on())
			node_add_cells(pmu, "AAPL,interrupts", IRQ_CUDA, 4);
		if (ofci_interrupts_on() && ofci_ic_cells2_on())
			node_add_cells(pmu, "interrupts", IRQ_CUDA2, 8);
		node_add_cell32(pmu, "interrupt-parent", pic->phandle);
		if (ofci_adb_on())
			node_add_cells(pmu, "AAPL,address", VIACUDA_ADDR, 4);

		struct of_node *rtc = node_add_child(pmu, node_new(ctx, "rtc"));
		node_add_str(rtc, "name", "rtc");
		node_add_str(rtc, "device_type", "rtc");
		node_add_str(rtc, "compatible", "rtc");
		if (ofci_powermgr_parcel_on() && ofci_compat_pilot_on())
			attach_parcel_pef_props(rtc, "via-pmu", "rtc",
			                        "driver,AAPL,MacOS,PowerPC", false);

		if (ofci_adb_on()) {
			struct of_node *adb = node_add_child(pmu, node_new(ctx, "adb"));
			node_add_str(adb, "name", "adb");
			node_add_str(adb, "device_type", "adb");
			if (ofci_compat_pilot_on())
				node_add_str(adb, "compatible", "pmu-99");
			node_add_cells(adb, "#address-cells", CELL_ONE, 4);
			node_add_cells(adb, "#size-cells", CELL_ZERO_PLACEHOLDER(), 4);

			struct of_node *kbd = node_add_child(adb, node_new(ctx, "keyboard@2"));
			node_add_str(kbd, "name", "keyboard");
			node_add_str(kbd, "device_type", "keyboard");
			node_add_cell32(kbd, "reg", 2);
			node_add_cells(kbd, "AAPL,has-embedded-fn-keys", KBD_FN_KEYS, 4);

			struct of_node *mouse = node_add_child(adb, node_new(ctx, "mouse@3"));
			node_add_str(mouse, "name", "mouse");
			node_add_str(mouse, "device_type", "mouse");
			node_add_cell32(mouse, "reg", 3);
			node_add_cell32(mouse, "#buttons", 1);

			node_add_str(aliases, "keyboard", "/pci@f2000000/mac-io@c/via-pmu@16000/adb/keyboard@2");
			node_add_str(aliases, "mouse",    "/pci@f2000000/mac-io@c/via-pmu@16000/adb/mouse@3");
			node_add_str(aliases, "adb",      "/pci@f2000000/mac-io@c/via-pmu@16000/adb");
		}
		node_add_str(aliases, "via-pmu", "/pci@f2000000/mac-io@c/via-pmu@16000");
		node_add_str(aliases, "rtc",     "/pci@f2000000/mac-io@c/via-pmu@16000/rtc");

		struct of_node *pmgt = node_add_child(pmu, node_new(ctx, "power-mgt"));
		node_add_str(pmgt, "name", "power-mgt");
		node_add_str(pmgt, "device_type", "power-mgt");
		if (ofci_compat_pilot_on())
			node_add_str(pmgt, "compatible", "via-pmu-99");
		node_add_str(pmgt, "registry-name", "extint-gpio1");
		node_add_cells(pmgt, "max-aux-power", CELL_ZERO, 4);
		node_add_prop(pmgt, "prim-info", PMU_PRIM_INFO, (int)sizeof(PMU_PRIM_INFO), false);
		if (ofci_powermgr_parcel_on() && ofci_compat_pilot_on())
			attach_parcel_pef_props(pmgt, "via-pmu-99", "power-mgt",
			                        "pef,AAPL,MacOS,PowerPC,register", true);

		struct of_node *batt = node_add_child(macio, node_new(ctx, "battery@0"));
		node_add_str(batt, "name", "battery");
		node_add_str(batt, "device_type", "battery");
		node_add_cells(batt, "reg", CELL_ZERO, 4);

		struct of_node *bl = node_add_child(macio, node_new(ctx, "backlight@f300"));
		node_add_str(bl, "name", "backlight");
		node_add_str(bl, "device_type", "backlight");
		node_add_cells(bl, "reg", BACKLIGHT_REG, 4);
		node_add_str(bl, "backlight-control", "pmu");
		if (ofci_powermgr_parcel_on() && ofci_compat_pilot_on())
			attach_parcel_pef_props(bl, "backlight", "backlight",
			                        "driver,AAPL,MacOS,PowerPC", true);
	} else {
	if (core99_g4) {
		/* Desktop Core99 shares KeyLargo's mac-io-gpio bank for CPU reset,
		 * timebase-enable, and CPU interrupt-enable lines. Omit laptop-only
		 * extint-gpio1 / PMU nodes here. */
		gpio = node_add_child(macio, node_new(ctx, "gpio@50"));
		node_add_str(gpio, "name", "gpio");
		node_add_str(gpio, "device_type", "gpio");
		node_add_str(gpio, "compatible", "mac-io-gpio");
		node_add_cells(gpio, "reg", REG_GPIO, 8);
		node_add_cells(gpio, "AAPL,address", GPIO_ADDR, 4);
		node_add_cells(gpio, "#address-cells", CELL_ONE, 4);
		node_add_cells(gpio, "#size-cells", CELL_ZERO_PLACEHOLDER(), 4);
		node_add_prop(gpio, "built-in", "", 0, false);
	}
	struct of_node *cuda = node_add_child(macio, node_new(ctx, "via-cuda@16000"));
	node_add_str(cuda, "name", "via-cuda");
	node_add_str(cuda, "device_type", "via-cuda");
	/* #212/#235 Track-2 fidelity carrier (NS_M18_OFCI_COMPAT, default-ON since 2026-07-12): via-cuda
	 * compatible — Parcelfile L95 (a=cuda b=via-cuda) attaches
	 * pef,AAPL,MacOS,PowerPC,register (via-cuda-1.2 PowerMgrPlugin). NOT a #201
	 * lever — #201 closed via the unrelated #80 heap-init patch (PR #251/#252).
	 * See ofci_compat_pilot_on() header. */
	if (ofci_compat_pilot_on())
		node_add_str(cuda, "compatible", "cuda");

	/* #212 / s376 (NS_M18_POWERMGR_PARCEL, default-ON for NewWorld): author the two
	 * device-matched parcel properties the ROM's OWN prop-parcel matcher
	 * 0x500014e0 reads per `Devices:device-tree:` node (m68k-disasm-proven):
	 *   key1 'pef,AAPL,MacOS,PowerPC,register' -> RegistryPropertyGet returns
	 *         {value-ptr, size}; PREPARE 0x50001230 uses them as the fragment
	 *         image ptr + len (descriptor +4/+8). So the property VALUE is the
	 *         RAW decompressed PEF and the LEN is the PEF byte-length.
	 *   key2 'code,AAPL,MacOS,name' -> value = the library-name C string, which
	 *         PREPARE strcpy's into the descriptor's inline name (+0x18).
	 * The matcher ALREADY RUNS on HEAVY (s375, HIT in-arena=2) but finds no node
	 * carrying key1; supplying it makes the ROM discover+PREPARE+register
	 * PowerMgrPlugin faithfully (we do NOT call RegisterCFragLibrary). This
	 * CORRECTS s374, which authored the wrong keys (AAPL,prepare_order + a prop
	 * named "PowerMgrPlugin"). Data is the REAL decompressed ROM parcel; see
	 * ofci_powermgr_parcel_on() for the full WHY + the honest poke-ledger note
	 * (this still crosses the :643-647 faithful-not-forge line — closest lever). */
	if (ofci_powermgr_parcel_on() && ofci_compat_pilot_on()) {
		uint8_t *pmp_pef = NULL; uint32_t pmp_len = 0; char pmp_name[64];
		if (extract_via_cuda_prop_parcel(&pmp_pef, &pmp_len, pmp_name, sizeof pmp_name)) {
			char *name_dup = strdup(pmp_name);                 /* code,...,name value (C string) */
			if (name_dup) {
				/* key1: the raw PEF image is the property value; len = PEF length. */
				node_add_prop(cuda, "pef,AAPL,MacOS,PowerPC,register",
				              pmp_pef, (int)pmp_len, false);
				struct of_prop *pf = cuda->props; while (pf && pf->next) pf = pf->next;
				if (pf) pf->owned = true;                       /* free PEF at teardown */
				/* key2: the library name (C string "PowerMgrPlugin\0"). */
				node_add_prop(cuda, "code,AAPL,MacOS,name",
				              name_dup, (int)strlen(name_dup) + 1, false);
				struct of_prop *pn = cuda->props; while (pn && pn->next) pn = pn->next;
				if (pn) pn->owned = true;                       /* free name_dup at teardown */
				fprintf(stderr, "[POWERMGR-PARCEL] authored via-cuda "
				        "'pef,AAPL,MacOS,PowerPC,register' (%u-byte PEF) + "
				        "'code,AAPL,MacOS,name'='%s' into the OF device tree\n",
				        pmp_len, name_dup);
			} else {
				free(pmp_pef);
			}
		}
	}
	node_add_cells(cuda, "reg", REG_VIACUDA, 8);
	if (ofci_aapl_interrupts_on() && ofci_ic_cells2_on())   /* #284: {0x19, sense=1 LEVEL} -- the 60Hz tick */
		node_add_cells(cuda, "AAPL,interrupts", IRQ_CUDA2, 8);
	else if (ofci_aapl_interrupts_on())
		node_add_cells(cuda, "AAPL,interrupts", IRQ_CUDA, 4);   /* 0x19 = 60Hz tick */
	if (ofci_interrupts_on() && ofci_ic_cells2_on())   /* #288: <00000019 00000001> */
		node_add_cells(cuda, "interrupts", IRQ_CUDA2, 8);
	node_add_cell32(cuda, "interrupt-parent", pic->phandle);
	/* #281: see the escc AAPL,address note. The Trampoline logs this one as
	 * "HandleSpecialNode: VIA base address = 0x%08X" -- 0xF3016000 on our map. */
	if (ofci_adb_on())
		node_add_cells(cuda, "AAPL,address", VIACUDA_ADDR, 4);  /* 0xF3016000 */

	/* #281/#212 — the ADB bus behind the Cuda, and its keyboard/mouse devices.
	 * See ofci_adb_on() above for the full WHY: this is the input surface the
	 * Trampoline's machine-description builder probes to derive ExtValid1 bit 58
	 * (the pre-USB keyboard/ADB callback capability). reg cells = the devices'
	 * ACTUAL ADB bus addresses in our emulated bus (machine/adb_stub.cpp:
	 * kbd_addr=2, mouse_addr=3). Gated default-ON for NewWorld (NS_M18_OFCI_ADB;
	 * force off with =0). */
	if (ofci_adb_on()) {
		struct of_node *adb = node_add_child(cuda, node_new(ctx, "adb"));
		node_add_str(adb, "name", "adb");
		node_add_str(adb, "device_type", "adb");
		/* One address cell (the 4-bit ADB device address), no size cells --
		 * an ADB device occupies a bus ADDRESS, not an address RANGE. */
		node_add_cells(adb, "#address-cells", CELL_ONE, 4);
		node_add_cells(adb, "#size-cells", CELL_ZERO_PLACEHOLDER(), 4);

		struct of_node *kbd = node_add_child(adb, node_new(ctx, "keyboard"));
		node_add_str(kbd, "name", "keyboard");
		node_add_str(kbd, "device_type", "keyboard");
		node_add_cell32(kbd, "reg", 2);        /* adb_stub.cpp kbd_addr = 2 */

		struct of_node *mouse = node_add_child(adb, node_new(ctx, "mouse"));
		node_add_str(mouse, "name", "mouse");
		node_add_str(mouse, "device_type", "mouse");
		node_add_cell32(mouse, "reg", 3);      /* adb_stub.cpp mouse_addr = 3 */
		/* #buttons = 1: the Classic 200-cpi mouse our ADB stub presents
		 * (handler id 2) is a one-button device. */
		node_add_cell32(mouse, "#buttons", 1);

		/* /aliases entries -- REAL resolving paths into the nodes just created
		 * (a dangling alias would answer the probe while naming a device that
		 * does not exist: a forge). `screen` names the /display node built below. */
		node_add_str(aliases, "keyboard", "/pci@f2000000/mac-io@c/via-cuda@16000/adb/keyboard");
		node_add_str(aliases, "mouse",    "/pci@f2000000/mac-io@c/via-cuda@16000/adb/mouse");
	}
	if (raw_nvram) {
		/* The retained OpenBIOS tree pairs flash NVRAM with via-cuda/rtc
		 * (tools/oracle-corpus/of-devicetree-901.json, device_paths_openbios).
		 * v02.28 parcel 25 matches device_type=rtc and parent name=via-cuda
		 * (flags 0xa); the ROM must attach its own Cuda RTC plugin. With this
		 * node absent, S3-27 observed RTCServicesLib's -2539 search branch.
		 * That init failure is suspected to unwind UTCUtils/ControlDefinitions/
		 * ControlsLib, leaving its installed AAFB patch with a stale RD.
		 * Describe the input only: no driver property, plugin table or reg is
		 * fabricated here. This diagnostic wire does not certify board fidelity. */
		struct of_node *rtc = node_add_child(cuda, node_new(ctx, "rtc"));
		node_add_str(rtc, "name", "rtc");
		node_add_str(rtc, "device_type", "rtc");
		node_add_str(rtc, "compatible", "rtc");
	}
	} /* !is_laptop */
	if (MachineDevAwacsEnabled()) {
		// KeyLargo Screamer/AWACS soundbus + soundchip node (gated by NS_M18_DEV_AWACS).
		//
		// SOURCES: the addresses and interrupts are this machine's own map (dev_awacs.h,
		// dev_openpic.h). Property names, IDs and the sound-objects vocabulary are Apple's:
		// a real Mac's device tree (tools/oracle-corpus/of-devicetree-powerbook6-4-ioreg.txt)
		// and the DAVAudio driver on the Mac OS 9.2.2 CD, which builds nodes like this one.
		struct of_node *davbus = node_add_child(macio, node_new(ctx, "davbus@14000"));
		node_add_str(davbus, "name", "davbus");
		node_add_str(davbus, "device_type", "soundbus");
		node_add_str(davbus, "compatible", "davbus");
		node_add_prop(davbus, "built-in", "", 0, false);
		static const uint32_t DAVBUS_REG[6] = {
			0xF3014000u, 0x00001000u,
			0xF3008000u, 0x00000100u,
			0xF3008100u, 0x00000100u
		};
		static const uint32_t DAVBUS_ADDRS[3] = {
			0xF3014000u, 0xF3008000u, 0xF3008100u
		};
		static const uint32_t DAVBUS_IRQS[6] = {
			0x18u, 1u, 0x09u, 0u, 0x0au, 0u
		};
		static const uint32_t DAVBUS_PRIOS[3] = { 2u, 4u, 4u };
		node_add_cellsN(davbus, "reg", DAVBUS_REG, 6);
		node_add_cellsN(davbus, "AAPL,address", DAVBUS_ADDRS, 3);
		node_add_cellsN(davbus, "interrupts", DAVBUS_IRQS, 6);
		node_add_cellsN(davbus, "AAPL,requested-priorities", DAVBUS_PRIOS, 3);
		node_add_cell32(davbus, "interrupt-parent", pic->phandle);

		struct of_node *snd = node_add_child(davbus, node_new(ctx, "sound"));
		node_add_str(snd, "name", "sound");
		node_add_str(snd, "device_type", "soundchip");
		static const char SND_COMPAT[] = "screamer\0awacs\0";
		node_add_prop(snd, "compatible", SND_COMPAT, sizeof(SND_COMPAT) - 1u, false);
		node_add_cell32(snd, "vendor-id", 0x106bu);    // Apple
		node_add_cell32(snd, "sub-frame", 0u);
		node_add_cell32(snd, "object-model-version", 1u);
		// A count, then 16.16 fixed-point rates; dev_awacs.cpp plays both.
		static const uint32_t SND_RATES[3] = { 2u, 22050u << 16, 44100u << 16 };
		node_add_cellsN(snd, "sample-rates", SND_RATES, 3);
		node_add_cell32(snd, "icon-id", (uint32_t)-16563);
		node_add_cell32(snd, "info-id", (uint32_t)-16572);
		node_add_cell32(snd, "name-id", (uint32_t)-16563);
		node_add_str(snd, "default-monitor", "none");

		// Describe only what dev_awacs.cpp models: one speaker that is always on (mask 0
		// matches any sense bits). It has no jacks, amplifier controls or subwoofer, and its
		// receive channel returns silence, so no recording source is offered. The optional
		// host microphone is a separate driver (SheepShaver/src/audio.cpp).
		// The list is NUL-separated and needs an empty entry at the end: Apple's Audio
		// Extension otherwise reads past it.
		static const char SND_OBJECTS[] =
			"output index 0 device-mask 0 device-match 0 icon-id -16563 name-id -20525 "
			"port-connection 2 port-type 0x6973706B model OutputPort\0"   // 'ispk'
			"input index 0 model NoInput\0";
		node_add_cell32(snd, "#-detects", 0u);
		node_add_cell32(snd, "#-features", 0u);
		node_add_cell32(snd, "#-outputs", 1u);
		node_add_cell32(snd, "#-inputs", 1u);
		node_add_prop(snd, "sound-objects", SND_OBJECTS, sizeof(SND_OBJECTS), false);
		fprintf(stderr, "[OFCI-AWACS] davbus@14000/sound published (NS_M18_DEV_AWACS=1)\n");
	}
	/* A display alias belongs to the display endpoint, not to ADB enumeration.
	 * Preserve the legacy alias condition when the new endpoint is disabled,
	 * while ensuring the authoritative device remains discoverable if ADB is
	 * independently switched off. */
	if (ofci_adb_on() || ofci_display_device_on())
		node_add_str(aliases, "screen", ofci_display_device_on()
			? (MachineAtiDisplayProbeEnabled()
			   ? ati_probe_alias_path(MachineAtiAgpTopologyEnabled())
			   : "/pci@f2000000/video@e")
			: "/display");

	/* #281/#480: Apple hardware exposes OHCI as a direct PCI function. The
	 * real-hardware oracle supplies BDF 00:1a.0 and identity 106b:003f; the
	 * assigned BAR names NewSheep's actual 0xF3030000 device aperture. */
	if (ofci_usb_on()) {
		static const char USB_COMPAT[] = "pci106b,3f\0pciclass,0c0310";
		const uint32_t usb_reg[10] = {
			0x0000d000u, 0, 0, 0, 0,
			0x0200d010u, 0, 0, 0, 0x00001000u
		};
		const uint32_t usb_assigned[5] = {
			0x8200d010u, 0, 0xF3030000u, 0, 0x00001000u
		};
		struct of_node *usb = node_add_child(pci, node_new(ctx, "usb@1a"));
		node_add_str(usb, "name", "usb");
		node_add_str(usb, "device_type", "usb");
		node_add_prop(usb, "compatible", USB_COMPAT, sizeof(USB_COMPAT), false);
		node_add_cell32(usb, "vendor-id", 0x106b);
		node_add_cell32(usb, "device-id", 0x003f);
		node_add_cell32(usb, "class-code", 0x000c0310);
		node_add_cell32(usb, "revision-id", 0);
		node_add_cell32(usb, "devsel-speed", 1);
		node_add_cell32(usb, "min-grant", 3);
		node_add_cell32(usb, "max-latency", 0x56);
		node_add_cells(usb, "#address-cells", CELL_ONE, 4);
		node_add_cells(usb, "#size-cells", CELL_ZERO, 4);
		node_add_cellsN(usb, "reg", usb_reg, 10);
		node_add_cellsN(usb, "assigned-addresses", usb_assigned, 5);
		node_add_cell32(usb, "interrupts", 1);
		fprintf(stderr, "[OFCI] /pci@f2000000/usb@1a: 106b:003f "
		        "class=0c0310 BAR0=0xf3030000+0x1000 INTA->OpenPIC 0x1d\n");
	}

	/* #2670 B2: the Apple GMAC as a direct PCI function, in the exact property
	 * set QEMU's OpenBIOS gives mac99's sungem (oracle capture:
	 * dumps/i2670-b2-oracle-of/of-eth.txt): identity cells, `interrupts`=<1>
	 * resolved through this bridge's interrupt-map (no AAPL,interrupts, as in the
	 * oracle), compatible="gmac" -- the ROM Parcelfile L100 matcher key that
	 * attaches lanLib,AAPL,MacOS,PowerPC -- the 2 MiB BAR0 in reg and
	 * assigned-addresses, and local-mac-address. Only the BAR address differs
	 * (dev_pci_config.h PCI_GMAC_BAR0_BASE says why). Not established: that the
	 * lanLib needs nothing beyond these keys; the device-access receipt in
	 * main_unix.cpp ([GMAC] lines) is what shows the driver actually attached. */
	if (ofci_gmac_on()) {
		static const char GMAC_COMPAT[] = "gmac";
		static const uint8_t GMAC_MAC[6] = GMAC_DEFAULT_MAC_INIT;
		const uint32_t devfn_hi = (uint32_t)PCI_GMAC_DEV << 11;
		const uint32_t gmac_reg[10] = {
			devfn_hi, 0, 0, 0, 0,
			0x02000010u | devfn_hi, 0, 0, 0, PCI_GMAC_BAR0_SIZE
		};
		const uint32_t gmac_assigned[5] = {
			0x82000010u | devfn_hi, 0, PCI_GMAC_BAR0_BASE, 0, PCI_GMAC_BAR0_SIZE
		};
		struct of_node *gm = node_add_child(pci, node_new(ctx, "ethernet@d"));
		node_add_str(gm, "name", "ethernet");
		node_add_cell32(gm, "vendor-id", PCI_GMAC_VENDOR_ID);
		node_add_cell32(gm, "device-id", PCI_GMAC_DEVICE_ID);
		node_add_cell32(gm, "revision-id", PCI_GMAC_REVISION);
		node_add_cell32(gm, "class-code", PCI_GMAC_CLASS_CODE);
		node_add_cell32(gm, "interrupts", PCI_GMAC_INTERRUPT_PIN);
		node_add_cell32(gm, "min-grant", PCI_GMAC_MIN_GNT);
		node_add_cell32(gm, "max-latency", PCI_GMAC_MAX_LAT);
		node_add_cell32(gm, "devsel-speed", 0);
		node_add_prop(gm, "fast-back-to-back", "", 0, false);
		node_add_prop(gm, "66mhz-capable", "", 0, false);
		node_add_cell32(gm, "cache-line-size", 0);
		node_add_str(gm, "device_type", "network");
		// Keep PCI and BAR accounting live while changing only the OT provider.
		const bool trial = of_ci_ethernet_driver() != OF_ETHER_GMAC;
		if (trial)
			publish_trial_ethernet_driver(gm);
		else
			node_add_prop(gm, "compatible", GMAC_COMPAT, sizeof(GMAC_COMPAT), false);
		node_add_cellsN(gm, "assigned-addresses", gmac_assigned, 5);
		node_add_cellsN(gm, "reg", gmac_reg, 10);
		node_add_prop(gm, "local-mac-address", GMAC_MAC, sizeof(GMAC_MAC), false);
		fprintf(stderr, "[OFCI] /pci@f2000000/ethernet@d: 106b:0021 rev 1 class=020000 "
		        "compatible=%s BAR0=0x%08x+0x%x INTA->OpenPIC 0x1c "
		        "local-mac-address=%02x:%02x:%02x:%02x:%02x:%02x [%s]\n",
		        trial ? "sheepstation,ethernet" : "gmac", PCI_GMAC_BAR0_BASE, PCI_GMAC_BAR0_SIZE,
		        GMAC_MAC[0], GMAC_MAC[1], GMAC_MAC[2], GMAC_MAC[3], GMAC_MAC[4],
		        GMAC_MAC[5], GMAC_ENV_GATE);
	}

	struct of_node *nvram = node_add_child(firmware_nvram ? root : macio, node_new(ctx, raw_nvram ? "nvram@fff04000" : "nvram"));
	node_add_str(nvram, "name", "nvram");
	node_add_str(nvram, "device_type", "nvram");
	if (firmware_nvram) node_add_str(nvram, "compatible", "nvram,flash");
    // Raw PowerMac3,1 ofctl input, not a recovered native CPU map. The wire's
    // sparse bank device stays at ff004000/ff006000; reg does not move it.
    if (raw_nvram) {
        node_add_cell32(nvram, "#bytes", 0x2000);
        const uint32_t reg[] = {0xfff04000u, 0x4000};
        node_add_cellsN(nvram, "reg", reg, 2);
    }

	/* dynamic concrete boot path: .../ata-3@20000/cdrom@0 (QEMU-behavioral)
	 *
	 * ★ ARCHITECTURE NOTE (SUPERSEDED — corrected 2026-07-06): the earlier note here said the $ABE9
	 * park is "NOT fixable in ROM / published only by a POST-mount System-RAM issuer / mount the disk".
	 * That premise was REFUTED by L1-L7 (#188 merged) and doubly-confirmed by the L8 ordering measure +
	 * Fable adjudication: on the oracle NRLib's real RD is installed at [0x1da4] at seq 2226 BEFORE the
	 * first $ABE9 dispatch (2227+), pre-DQE/pre-mount. So the park IS fixable IN ROM, pre-park.
	 * The park lever = a pre-park, InitTraps-adjacent BY-NAME CONNECT whose import closure pulls
	 * NameRegistryLib (per-import body 0x500e1434 -> NR_Init 0x50181a50 -> RD into [0x1da4]); HEAVY
	 * skips it (0x500e1434 = 0-hit). Fix = the S40 producer (epic #137); this ata-3 node's OF-device /
	 * native-driver-loader channel is DOWNSTREAM of the park (refuted AS A CLASS as the park lever).
	 * The dev_ata transport is still needed DOWNSTREAM for the real System-load mount (not the park).
	 * See docs/archive/2026-07/newworld-boot/WHY-DISK-MOUNT.md, oracle-corpus/L8-* + FABLE-adjudication-* logs. */
	struct of_node *ata = node_add_child(macio, node_new(ctx, "ata-3@20000"));
	node_add_str(ata, "name", "ata-3");
	node_add_str(ata, "device_type", "ata");
	/* #194: the ata-3 taskfile register aperture (0xF3020000, 0x1000). MISSING until
	 * now (every mac-io sibling carries `reg`); the Mac ROM ATA Manager reads it to
	 * locate the IDE taskfile before probing the bus. Gated with dev_ata (NS_M18_DEV_ATA):
	 * advertise the aperture only when a real device backs it, so we never point the
	 * ATA Manager at an empty macio-stub window. */
	/* #2847 option (ii) D1: read the gate the way main_unix.cpp's registration does
	 * ("0" = off).  WHY: this used to test PRESENCE only, so NS_M18_DEV_ATA=0 left the
	 * device unregistered while still advertising its aperture here, and the ATA Manager
	 * then probed an unmodelled window.  The two readers of one gate must agree.  Product
	 * profiles and SiliconSheep set "1", and unset is unchanged, so they see no change.
	 * What DOES change: any value main_unix reads as off ("0", a leading '0', or empty) no
	 * longer advertises reg/AAPL,address/model/pio-timing.  That includes a manual
	 * ATAPI-only boot (NS_M18_DEV_ATA=0 NS_M18_DEV_ATAPI=1), whose ATAPI unit sits at
	 * 0xF3021000, not in this aperture; that config is UNMEASURED with this change.  Only the
	 * #2847 D1 HLE-disk lane was booted with it.  (Plain terms: when ATA is switched off we
	 * stop telling Mac OS there is an ATA controller to probe.) */
	if (MachineDevAtaEnabled() && MachineProfileIsNewWorld()) {
		node_add_cells(ata, "reg", REG_ATA, 8);
		node_add_cells(ata, "AAPL,address", ATA_ADDRS, 8);
		node_add_str(ata, "model", "ata-3");
		node_add_cells(ata, "AAPL,pio-timing", ATA_PIO_TIMING, 32);
		fprintf(stderr, "[OFCI-ATA] ata-3@20000 reg = <0xF3020000 0x1000> "
		        "AAPL,address = <0xF3020000 0xF3008800> "
		        "model='ata-3' AAPL,pio-timing=<32-byte real-hardware value> "
		        "(NS_M18_DEV_ATA; Core99 AIM input contract)\n");
	}
	/* #194 s402: author the REAL KeyLargo ATA AIM driver parcel onto ata-3 so the
	 * ROM's own native-driver-loader CFM-connects it, registers the ATA bus, and
	 * probes dev 0/1 -> ATA_GetDevConfig succeeds -> the milestone-5 ATADisk
	 * load/CSOD loop converges. Full contract: compatible='keylargo-ata' (matcher
	 * key) + the decompressed AIM PEF under 'driver,AAPL,MacOS,PowerPC'. This is the
	 * PowerMgrPlugin producer pattern (s376/#304) applied to the ATA AIM. Needs
	 * dev_ata behind the node + NS_M18_DT_MIRROR_FULL (AIM PEF-load touches the DT
	 * past 0x64040000). Default-OFF (NS_M18_KEYLARGO_ATA_PARCEL). */
	if (ofci_keylargo_ata_parcel_on() && MachineProfileIsNewWorld()) {
		if (!ofci_compat_drivers_on())   /* supply the matcher key if compat-drivers didn't */
			node_add_str(ata, "compatible", "keylargo-ata");
		uint8_t *kla_pef = NULL; uint32_t kla_len = 0;
		if (extract_keylargo_ata_driver_parcel(&kla_pef, &kla_len)) {
			node_add_prop(ata, "driver,AAPL,MacOS,PowerPC", kla_pef, (int)kla_len, false);
			struct of_prop *pf = ata->props; while (pf && pf->next) pf = pf->next;
			if (pf) pf->owned = true;   /* free the PEF at teardown */
			fprintf(stderr, "[KEYLARGO-ATA-PARCEL] authored ata-3 'driver,AAPL,MacOS,PowerPC' "
			        "(%u-byte AIM PEF) + compatible='keylargo-ata' into the OF device tree\n", kla_len);
		}
	}
	/* #212/#235 Track-2 fidelity carrier (NS_M18_OFCI_COMPAT_DRIVERS sub-gate, still default-OFF): KeyLargo
	 * ATA compatible — Parcelfile L114 (a=keylargo-ata b=ata) attaches
	 * driver,AAPL,MacOS,PowerPC (keylargo-ata-1.2.8). Faithful for PowerMac3,1
	 * Sawtooth (KeyLargo I/O); cross-machine confirmed (real PowerMac3,1 dump +
	 * independent PowerBook6,4 capture, #234 — though the PowerBook's own ata-3
	 * child also serves this exact string). This is a driver-family fragment
	 * (heap via driver CFM-load), not a pef,prepare carrier — and NOT a #201
	 * lever (#201 closed via the unrelated #80 heap-init patch, PR #251/#252).
	 * DRIVER sub-gate (default-OFF): matching it fires an unsupported PEF-load path
	 * that faults at guest 0x64040000 — see ofci_compat_drivers_on(). #194 disk. */
	if (ofci_compat_drivers_on())
		node_add_str(ata, "compatible", "keylargo-ata");
	const uint8_t *irq_ide2 = (ofci_atapi_dma_on() || ofci_ata_disk_dma_on())
	    ? IRQ_IDE2_DMA_EDGE : IRQ_IDE2;   /* #2524 */
	if (ofci_aapl_interrupts_on() && ofci_ic_cells2_on())   /* #284: {src,sense} pairs */
		node_add_cells(ata, "AAPL,interrupts", irq_ide2, 16);
	else if (ofci_aapl_interrupts_on())
		node_add_cells(ata, "AAPL,interrupts", IRQ_IDE, 8);     /* IDE0 0x0d, IDE1 0x0e */
	if (ofci_interrupts_on() && ofci_ic_cells2_on())   /* #288: the STANDARD name */
		node_add_cells(ata, "interrupts", irq_ide2, 16);
	node_add_cell32(ata, "interrupt-parent", pic->phandle);
	struct of_node *cdrom = node_add_child(ata, node_new(ctx, "cdrom@0"));
	node_add_str(cdrom, "name", "cdrom");
	node_add_str(cdrom, "device_type", "block");
	/* S-B.1 (#101 #183): the boot-volume block node the /chosen bootpath names. Its
	 * read-blocks resolves through the globally-registered disk_backend (call-method
	 * table), which serves real host-medium sectors when NS_M18_DISK_SERVE is on. This
	 * is the OF-CI bootstrap boot device (recon 2026-07-04-sb-bootstrap-reach.md); the
	 * guest mounts it and produces the DQE/DCE/System itself — no forged guest state. */
	if (disk_bootdev_on()) {
		/* The modeled medium is ATA device 1 (slave): device 0 is the optical
		 * cdrom@0 sibling.  QEMU's same Core99 CD-master/disk-slave topology and
		 * the PowerBook6,4 aliases both expose this member as disk@1. */
		struct of_node *bootdisk = node_add_child(ata, node_new(ctx, "disk@1"));
		node_add_str(bootdisk, "name", "disk");
		node_add_str(bootdisk, "device_type", "block");
		const char *bp_env = MachineOfciBootpathRaw();
		fprintf(stderr, "[DISK-BOOTDEV] boot-volume block node disk@1 + /chosen "
		        "bootpath '%s' exposed (NS_M18_DISK_BOOTDEV; serve needs "
		        "NS_M18_DISK_SERVE)\n", (bp_env && *bp_env) ? bp_env : BOOTPATH_DISK);
	}
	/* #2847 (ii) follow-up: the .Disk HLE boot drive's own node, named by the bootpath
	 * above.  StartLib resolves the bootpath to a Name Registry entry and accepts a
	 * drive only when that drive's Driver Gestalt 'nmrg' answer is the same entry
	 * (disk.cpp; the seam stub looks it up, rom_patches.cpp).  WHY under mac-io and not
	 * ata-3: StartLib's walk (+0x4bb0) treats an '@0' child of an ata/ide/scsi/pci/usb
	 * parent by bus rules, but reads "reg" word 0 for any other parent, which is the
	 * case PK-7 measured working (#2851).  name/device_type copy the existing boot-volume
	 * block node disk@1.  "reg" is <0 0> because mac-io carries #address-cells=1 and
	 * #size-cells=1; word 0 is the unit StartLib compares.  No compatible and no driver
	 * property, so no driver loader matches it.  It does NOT make this an ATA device. */
	if (of_ci_ii_boot_disk_startlib_on()) {
		struct of_node *hledisk = node_add_child(macio, node_new(ctx, "disk@0"));
		node_add_str(hledisk, "name", "disk");
		node_add_str(hledisk, "device_type", "block");
		static const uint32_t hle_disk_reg[] = {0, 0};
		node_add_cellsN(hledisk, "reg", hle_disk_reg, 2);
		fprintf(stderr, "[II-DISK] OF node /pci/mac-io/disk@0 (name=disk device_type=block "
		        "reg=<0 0>) for the .Disk HLE StartLib identity\n");
	}
	/* PCI-config-probe over-provision (P-M3): answer the dynamic getprop family */
	node_add_cells(ata, "vendor-id", CELL_ZERO_PLACEHOLDER(), 4);
	node_add_cells(ata, "device-id", CELL_ZERO_PLACEHOLDER(), 4);
	node_add_cells(ata, "class-code", CELL_ZERO_PLACEHOLDER(), 4);

	/* S40 stage-1 (#40, gated NS_M18_NDRV_STAGE1 ∧ NewWorld): attach a native
	 * 'ndrv' driver so the ROM native-driver loader at 0x50001980 finds a
	 * "driver,AAPL,MacOS,PowerPC" PEF on this storage node, CFM-loads+registers
	 * it, sets [+0x2c]&1 (driverRuntime kDriverIsLoadedUponDiscovery) → its
	 * per-node completion flag latches → the loop terminates (clears the
	 * 0x50001be6 hang). The PEF is a minimal stub (no-op DoDriverIO returning
	 * noErr); real disk I/O = stage-2 host-file bridge. */
	if (MachineNdrvStage1Enabled() && MachineProfileIsNewWorld()) {
		node_add_prop(ata, "driver,AAPL,MacOS,PowerPC", s40_min_ndrv,
		              (int)s40_min_ndrv_len, false);
		fprintf(stderr, "[S40-NDRV] stage-1 'ndrv' PEF (%u bytes) attached to "
		        "ata-3@20000 driver,AAPL,MacOS,PowerPC\n", s40_min_ndrv_len);
	}

	/* #328 Stage-C v5: reposition -- see ofci_display_pci_on()'s block comment
	 * for the full WHY (the v4 confirmer's negative: authored but never read).
	 * Gate-off keeps the pre-v5 parent/name (root, "display") exactly. Device
	 * slot 0x10 on our pci@f2000000 is an unused nominal PCI device number
	 * (mac-io already occupies 0xc; ata-3/via-cuda/escc/usb are mac-io
	 * children, not pci-direct, so slot 0x10 collides with nothing else on
	 * this bus). */
	const bool display_device_on = ofci_display_device_on();
	const bool display_pci_on = ofci_display_pci_on();
	const bool ati_probe_on = MachineAtiDisplayProbeEnabled();
	const bool ati_apertures_on =
	    display_device_on && MachineAtiAperturesEnabled();
	const bool ati_agp_topology_on = MachineAtiAgpTopologyEnabled();
	/* The production device uses QEMU mac99's measured, collision-free 00:0e.0
	 * placement.  Keep #328's property-only experiment at its historical 0x10
	 * so enabling that old gate does not silently change its A/B.  The default-
	 * off AGP discriminator moves ATI coherently to 00:10.0. */
	const uint32_t DISPLAY_PCI_DEVNUM = ati_agp_topology_on
	    ? 0x10 : (display_device_on ? 0x0e : 0x10);

	struct of_node *display_pci = pci;
	if (ati_agp_topology_on) {
		/*
		 * The PowerBook6,4 corpus establishes the separate UniNorth nexus and
		 * the 106b:0034 uni-north-agp@b identity.  The separately measured iMac
		 * G3 ATI machine shape places its display function as a direct sibling
		 * of that identity node, so the tree below preserves that relationship.
		 * QEMU's
		 * pci_unin_map_irq() plus mac_newworld wiring establishes that slot
		 * 0x10 INTA selects UniNorth output zero/source 0x1b.  Source 0x1b is
		 * therefore an emulator-model routing choice, not an asserted exact
		 * PowerBook ATI interrupt value.
		 */
		struct of_node *agp_pci =
		    node_add_child(root, node_new(ctx, "pci@f0000000"));
		node_add_str(agp_pci, "name", "pci");
		node_add_str(agp_pci, "device_type", "pci");
		node_add_str(agp_pci, "compatible", "uni-north");
		node_add_str(agp_pci, "model", "AAPL,UniNorth");
		node_add_cells(agp_pci, "reg", REG_PCI_AGP, sizeof(REG_PCI_AGP));
		node_add_cells(agp_pci, "#address-cells", CELL_THREE, 4);
		node_add_cells(agp_pci, "#size-cells", CELL_TWO, 4);
		node_add_cells(agp_pci, "bus-range", BUS_RANGE_0_0, 8);
		node_add_cells(agp_pci, "ranges", RANGES_PCI_AGP_ATI,
		               sizeof(RANGES_PCI_AGP_ATI));
		node_add_cells(agp_pci, "#interrupt-cells", CELL_ONE, 4);
		node_add_cell32(agp_pci, "interrupt-parent", pic->phandle);
		const uint32_t agp_irq_mask[4] = {0x0000f800u, 0, 0, 0};
		const uint32_t agp_irq_row[7] = {
			0x00008000u, 0, 0, 0, pic->phandle, 0x1b, 1
		};
		const int agp_row_cells = ofci_ic_cells2_on() ? 7 : 6;
		node_add_cellsN(agp_pci, "interrupt-map-mask", agp_irq_mask, 4);
		node_add_cellsN(agp_pci, "interrupt-map", agp_irq_row,
		                agp_row_cells);

		static const char AGP_COMPAT[] = "pci106b,34\0pciclass,060000";
		struct of_node *agp =
		    node_add_child(agp_pci, node_new(ctx, "uni-north-agp@b"));
		node_add_str(agp, "name", "uni-north-agp");
		node_add_str(agp, "device_type", "uni-north-agp");
		node_add_prop(agp, "compatible", AGP_COMPAT, sizeof(AGP_COMPAT), false);
		node_add_cell32(agp, "vendor-id", 0x106b);
		node_add_cell32(agp, "device-id", 0x34);
		node_add_cell32(agp, "class-code", 0x00060000);
		node_add_cell32(agp, "revision-id", 0);
		node_add_cell32(agp, "devsel-speed", 1);
		node_add_cell32(agp, "min-grant", 0);
		node_add_cell32(agp, "max-latency", 0);
		const uint32_t agp_reg[5] = {0x00005800u, 0, 0, 0, 0};
		node_add_cellsN(agp, "reg", agp_reg, 5);
		node_add_prop(agp, "assigned-addresses", NULL, 0, false);
		/* AGPLib discovers its target by this real-hardware boolean property;
		 * identity and PCI class alone leave OpenDriver(".AGP") with no target.
		 * In plain terms, label the modeled bridge as the AGP target it is. */
		node_add_prop(agp, "AGP_Target", NULL, 0, false);
		display_pci = agp_pci;
	}
	if ((display_device_on && !ati_agp_topology_on) || ofci_usb_on() || ofci_gmac_on()) {
		/*
		 * Genuine PCI interrupt routing. Both captured Apple PCI nexus trees
		 * keep endpoint `interrupts=<1>` but put zero in every map row's
		 * child-interrupt cell and mask that cell off. QEMU's UniNorth
		 * swizzle maps slot 0x0e INTA to output 2; mac_newworld wires outputs
		 * 0..3 to OpenPIC sources 0x1b..0x1e, so this row resolves to source
		 * 0x1d, level.
		 * The guest endpoint carries only its PCI-local pin number below.
		 * Runtime AAPL,interrupts/driver-ist remain the ROM/DriverServices
		 * producer's responsibility; the host authors neither property.
		 */
		const uint32_t pci_irq_mask[4] = {
			0x0000f800u, 0, 0, 0
		};
		const int row_cells = ofci_ic_cells2_on() ? 7 : 6;
		uint32_t pci_irq_map[21];
		int map_cells = 0;
		if (display_device_on && !ati_agp_topology_on) {
			const uint32_t row[7] = {
				(uint32_t)(DISPLAY_PCI_DEVNUM << 11), 0, 0,
				0, pic->phandle, 0x1d, 1
			};
			memcpy(pci_irq_map + map_cells, row, row_cells * sizeof(uint32_t));
			map_cells += row_cells;
		}
		if (ofci_usb_on()) {
			const uint32_t row[7] = {
				(uint32_t)(0x1a << 11), 0, 0,
				0, pic->phandle, 0x1d, 1
			};
			memcpy(pci_irq_map + map_cells, row, row_cells * sizeof(uint32_t));
			map_cells += row_cells;
		}
		if (ofci_gmac_on()) {
			/* #2670: slot 0x0d INTA swizzles to UniNorth output (13+0)&3 = 1,
			 * which mac_newworld wires to OpenPIC 0x1b+1 = 0x1c, level. */
			const uint32_t row[7] = {
				(uint32_t)(PCI_GMAC_DEV << 11), 0, 0,
				0, pic->phandle, 0x1c, 1
			};
			memcpy(pci_irq_map + map_cells, row, row_cells * sizeof(uint32_t));
			map_cells += row_cells;
		}
		node_add_cells(pci, "#interrupt-cells", CELL_ONE, 4);
		node_add_cell32(pci, "interrupt-parent", pic->phandle);
		node_add_cellsN(pci, "interrupt-map-mask", pci_irq_mask, 4);
		node_add_cellsN(pci, "interrupt-map", pci_irq_map, map_cells);
	}
	struct of_node *video = display_pci_on
	    ? node_add_child(display_pci, node_new(ctx, ati_probe_on
	                                                   ? ati_probe_unit_name(ati_agp_topology_on)
	                                                   : (display_device_on ? "video@e"
	                                                                        : "display@10")))
	    : node_add_child(root, node_new(ctx, "display"));
	/* OpenBIOS publishes QEMU's working pair as QEMU,VGA@e with
	 * DriverDescription.nameInfo="QEMU,VGA"; classic SheepShaver publishes
	 * the equivalent pair as node "video" with nameInfo="video".  Preserve
	 * that internally coherent identity for the authoritative endpoint.
	 * A live A/B proved name equality is not sufficient to make Display
	 * Manager open the driver, so do not treat this as the selection fix.
	 * `device_type` remains the separate "display" class identity. */
	node_add_str(video, "name", ati_probe_on ? ati_probe_node_name()
	                                        : (display_device_on ? "video" : "display"));
	node_add_str(video, "device_type", "display");
	if (ati_agp_topology_on) {
		/* This boolean is the matching real-hardware half of AGP_Target.  It
		 * lets AGPLib pair the ATI function with the modeled bridge; it does not
		 * allocate memory or claim that a 3D command completed. */
		node_add_prop(video, "AGP_Master", NULL, 0, false);
		/* The ROM NDRV consumes this firmware-authored aperture size before it
		 * can build a GART. It uses 32 MiB for Rage128 siblings, while Rage128Pk
		 * is firmware-provisioned and therefore misses that internal fallback.
		 * In plain terms, supply the same family-sized block on the path that
		 * expects firmware to describe it; this reserves no host/guest memory and
		 * does not make an allocation pass. */
		node_add_cell32(video, "AGP_Address_Block", 0x02000000u);
	}
	if (display_device_on)
		node_add_cell32(video, "interrupts", 1); /* PCI INTA, via host map */
	/*
	 * #860/#681: AAPL,interrupts on the DISPLAY node. Default OFF pending the
	 * A/B this exists to run.
	 *
	 * The node carries `interrupts = 1` -- a PCI INTA PIN number -- and the PCI
	 * bridge's interrupt-map already routes that pin to OpenPIC source 0x1d
	 * (0x1b under AGP topology). What it has never carried is the APPLE property,
	 * which is the one measured-consumed by drivers here (see the AAPL,interrupts
	 * discussion above: the machine-description builder getprops it, and we have
	 * NEVER served `interrupts` in that role).
	 *
	 * Why it matters: on the ATI probe path our inline Sheep NDRV is deliberately
	 * withheld, so the real ATY,Rage128Pk fragment owns the node. That driver
	 * drives the card correctly (PM4, scanout, hardware cursor) but never services
	 * the vblank interrupt -- measured at irq_assertions=1, irq_deassertions=0
	 * across 1068 ticks, on BOTH candidate sources. Our own NDRV does not need
	 * this property (it binds per-node and registers its VBL service directly),
	 * which is exactly why the gap was invisible until the ATI path removed it.
	 *
	 * Sense = 1 (LEVEL), matching every device IRQ line in the real KeyLargo dump
	 * and the physical behaviour of a PCI INTA open-drain output.
	 */
	/* A/B: the driver disengaging on an added INTERRUPT property is surprising --
	 * OF driver matching keys on name/compatible, not on interrupts. So isolate
	 * the two properties rather than assume they act together:
	 *   =1 / =both   publish AAPL,interrupts AND interrupt-parent (Round 52)
	 *   =aapl        publish AAPL,interrupts only
	 *   =parent      publish interrupt-parent only
	 * If interrupt-parent alone is what costs the ATI binding -- plausible, since
	 * it re-parents the node's interrupt domain and could break the bridge's
	 * interrupt-map traversal -- then AAPL,interrupts alone may keep ATI engaged
	 * AND supply the VBL, which is the outcome #681 actually needs. */
	if (display_device_on && !MachineEnvValueIsOff(MachineVideoAaplInterruptsRaw()) &&
	    MachineVideoAaplInterruptsRaw() != NULL) {
		const char *mode = MachineVideoAaplInterruptsRaw();
		const bool want_aapl   = !(mode && strcmp(mode, "parent") == 0);
		const bool want_parent = !(mode && strcmp(mode, "aapl") == 0);
		/* Literals rather than the dev_openpic.h names: this translation unit
		 * does not include that header, and the same two values are already
		 * written literally in the PCI interrupt-map above (0x1d / 0x1b). */
		const uint32_t src = ati_agp_topology_on ? 0x1bu : 0x1du;
		if (want_aapl) {
			if (ofci_ic_cells2_on()) {
				const uint32_t cells[2] = { src, 1u };  /* {source, sense=level} */
				node_add_cellsN(video, "AAPL,interrupts", cells, 2);
			} else {
				const uint32_t cells[1] = { src };
				node_add_cellsN(video, "AAPL,interrupts", cells, 1);
			}
		}
		if (want_parent)
			node_add_cell32(video, "interrupt-parent", pic->phandle);
		fprintf(stderr, "[ATI-IRQ] display node: AAPL,interrupts=%s<0x%02x%s> "
		        "interrupt-parent=%s (NS_M18_VIDEO_AAPL_INTERRUPTS=%s)\n",
		        want_aapl ? "" : "(withheld) ", (unsigned)src,
		        ofci_ic_cells2_on() ? " 1" : "",
		        want_parent ? "published" : "(withheld)",
		        mode ? mode : "1");
	}
	if (display_pci_on) {
		/* PCI identity (Table 10-1-class properties): class-code = display
		 * controller (0x00030000, standard PCI class/subclass/prog-if). vendor-
		 * id/device-id = the QEMU/Red Hat "std VGA" pair (0x1234/0x1111) --
		 * chosen deliberately because NO real macOS driver claims it (unlike
		 * e.g. ATI's 0x1002, which would invite the ATY ndrv instead of the
		 * COFB fallback/parcel path this issue is building); revision-id/
		 * devsel-speed/min-grant/max-latency = 0 (a fixed, unclocked device --
		 * the same convention real PCI device trees use for a minimal/synthetic
		 * function). None of these existed on this node before v5; ata-3 has
		 * vendor-id/device-id/class-code too but as P-M3 zero-placeholders
		 * (line ~2195, "answer the dynamic getprop family" -- presence without
		 * claiming a real identity). Ours are deliberately non-zero/real-shaped
		 * per this task's spec, since here the IDENTITY is the point: a
		 * plausible-but-unclaimed PCI display function is what should let a
		 * generic enumeration pass notice the node at all. */
		node_add_cell32(video, "class-code", 0x00030000);
		node_add_cell32(video, "vendor-id",
		                ati_probe_on ? PCI_ATI_DISPLAY_VENDOR_ID
		                             : PCI_DISPLAY_VENDOR_ID);
		node_add_cell32(video, "device-id",
		                ati_probe_on ? ati_probe_device_id()
		                             : PCI_DISPLAY_DEVICE_ID);
		node_add_cell32(video, "revision-id", 0);
		node_add_cell32(video, "devsel-speed", 0);
		node_add_cell32(video, "min-grant", 0);
		node_add_cell32(video, "max-latency", 0);
		/* reg: a nominal PCI CONFIG-SPACE locator for this device's own slot
		 * (phys.hi only meaningful bits set: ss=00 config-space, device=
		 * DISPLAY_PCI_DEVNUM, function=0; phys.mid/lo/size=0 -- there is no
		 * separate config-space "memory" to size). This is the node's place
		 * on the bus, NOT the framebuffer -- that is assigned-addresses below,
		 * which is the property that actually matters for the fallback to
		 * find real pixels. */
		if (display_device_on) {
			/* IEEE-1275 PCI `reg` contains the config-space locator followed
			 * by one size template for every implemented BAR.  The production
			 * device exposes the fixed, prefetchable BAR0 scanout aperture and
			 * a 4 KiB non-prefetchable BAR1 control plane. The ATI-only probe
			 * adds BAR2 because the selected Rage128Pk fragment was measured
			 * requesting config register 0x18. The base/span are a capture
			 * assignment pending real-hardware validation; its semantics-free
			 * traffic aperture does not claim a Rage register implementation.
			 * phys.hi's `n` bit reports that these fixed host mappings cannot
			 * relocate independently of the model. */
			if (ati_apertures_on) {
				/* Rage128 APER1 is the upper half of BAR0, not BAR1. The real
				 * BAR1 is nevertheless a 256-byte PCI-I/O alias of BAR2's first
				 * registers. Preserve BAR0/BAR1/BAR2 config order because the
				 * driver's resource helper selects entries by config-register
				 * tag; this is not NewSheep's synthetic NSDP memory BAR. */
				const uint32_t reg[20] = {
					(uint32_t)(DISPLAY_PCI_DEVNUM << 11), 0, 0, 0, 0,
					0xc2000010u | (DISPLAY_PCI_DEVNUM << 11), 0,
					PCI_ATI_DISPLAY_BAR0_BASE, 0,
					ati_probe_bar0_size(),
					0x81000014u | (DISPLAY_PCI_DEVNUM << 11), 0,
					PCI_ATI_DISPLAY_BAR1_BASE, 0,
					PCI_ATI_DISPLAY_BAR1_SIZE,
					0x82000018u | (DISPLAY_PCI_DEVNUM << 11), 0,
					PCI_ATI_DISPLAY_BAR2_BASE, 0,
					ati_probe_bar2_size()
				};
				node_add_cellsN(video, "reg", reg, 20);
			} else if (ati_probe_on) {
				const uint32_t reg[20] = {
					(uint32_t)(DISPLAY_PCI_DEVNUM << 11), 0, 0, 0, 0,
					0xc2000010u | (DISPLAY_PCI_DEVNUM << 11), 0,
					0x81000000u, 0, 0x01000000u,
					0x82000014u | (DISPLAY_PCI_DEVNUM << 11), 0,
					0x82000000u, 0, 0x00001000u,
					0x82000018u | (DISPLAY_PCI_DEVNUM << 11), 0,
					PCI_ATI_DISPLAY_BAR2_BASE, 0,
					ati_probe_bar2_size()
				};
				node_add_cellsN(video, "reg", reg, 20);
			} else {
				const uint32_t reg[15] = {
					(uint32_t)(DISPLAY_PCI_DEVNUM << 11), 0, 0, 0, 0,
					0xc2000010u | (DISPLAY_PCI_DEVNUM << 11), 0,
					0x81000000u, 0, 0x01000000u,
					0x82000014u | (DISPLAY_PCI_DEVNUM << 11), 0,
					0x82000000u, 0, 0x00001000u
				};
				node_add_cellsN(video, "reg", reg, 15);
			}
		} else {
			const uint32_t reg[5] = {
				(uint32_t)(DISPLAY_PCI_DEVNUM << 11), 0, 0, 0, 0
			};
			node_add_cellsN(video, "reg", reg, 5);
		}
		fprintf(stderr, "[OFCI] /display: repositioned under /pci@%s as "
		        "'%s@%x' (%s); class-code=0x00030000 "
		        "vendor-id=0x%04x device-id=0x%04x\n",
		        ati_agp_topology_on ? "f0000000" : "f2000000",
		        ati_probe_on ? ati_probe_node_name()
		                     : (display_device_on ? "video" : "display"),
		        (unsigned)DISPLAY_PCI_DEVNUM,
		        display_device_on ? "NS_M18_DISPLAY_DEVICE" : "NS_M18_DISPLAY_PCI",
		        ati_probe_on ? PCI_ATI_DISPLAY_VENDOR_ID : PCI_DISPLAY_VENDOR_ID,
		        ati_probe_on ? ati_probe_device_id() : PCI_DISPLAY_DEVICE_ID);
	}
	/* #328 Stage-C binding edits (oracle-pinned Task-0,
	 * docs/archive/2026-07/planning/newsheep/2026-07-23-328-display-output-plan.md, Stage C /
	 * lever b). Goal: make this node look enough like a REAL placeholder
	 * display that the guest's already-loaded .Display_Video_Apple_COFB
	 * ("Non-existent hardware") driver (seen loaded on our boot, CHANGELOG
	 * 2026-07-22) binds to it and adopts screen_base as ScrnBase, instead of
	 * falling back to a heap framebuffer (the Stage-A/B finding: the Finder
	 * DOES draw a fully legible desktop -- just into memory nothing here
	 * watches; render-proof PNGs banked under
	 * /Users/Shared/macemu/newsheep-first-finder-20260723/).
	 *
	 * Oracle: tools/oracle-corpus/of-devicetree-powerbook6-4-ioreg.txt, a REAL
	 * PowerBook6,4's live ioreg dump, which has TWO actual display nodes:
	 *   - NVDA,Display-A@0 (the machine's real LCD panel): display-type="LCD"
	 *     (line 688), AAPL,gray-page=<00000001> (line 674),
	 *     AAPL,address=<...> (line 696), AAPL,boot-display=<> EMPTY (line 704).
	 *   - NVDA,Display-B@1 (the secondary display, no physical panel behind
	 *     it): display-type="NONE" (line 739), AAPL,gray-page=<00000001>
	 *     (line 737), AAPL,address=<...> (line 736). (AAPL,gray-page also
	 *     appears on an unrelated PCI bridge node at line 616 -- confirming
	 *     it is not display-A-specific, just a standard display-family cell.)
	 *
	 * display-type "NONE" (not the pre-existing "LCD"): we have no real panel
	 * behind this node -- it is exactly Display-B's "no physical panel" case,
	 * and "NONE" is the documented marker a "Non-existent hardware" COFB
	 * driver expects. Publishing "LCD" here would claim a panel we don't have.
	 *
	 * AAPL,boot-display (empty, zero-length): the OS's boot-display node
	 * SELECTOR (oracle line 704) -- present on the real boot/active display;
	 * the leading candidate for the actual load-bearing bind trigger. It
	 * appears on Display-A (the LCD) rather than Display-B in the oracle, but
	 * our node is the ONLY (and therefore boot) display we publish, so we
	 * carry it here regardless of the display-type choice above.
	 *
	 * AAPL,address (cell32 screen_base), ALONGSIDE the pre-existing plain
	 * `address`: both forms are present on every real display node in the
	 * oracle (lines 696/736); the guest is documented (this Task-0) to read
	 * the AAPL,-prefixed form specifically.
	 *
	 * RETRACTED premise: an earlier pass assumed /chosen needs to reference
	 * the display node (e.g. a "display" ihandle property). The oracle
	 * /chosen dump (tools/oracle-corpus/of-devicetree-powermac31-ofctl.json)
	 * shows a REAL Power Mac's /chosen carries ONLY "name" -- no display
	 * reference of any kind. So /chosen is deliberately NOT touched here.
	 *
	 * NOT added: AAPL,bridge-video-driver -- a grep of the entire oracle
	 * corpus (every .txt/.json file under tools/oracle-corpus/) finds zero
	 * occurrences on any real node; authoring it would be inventing a
	 * property no real hardware carries, i.e. a forge.
	 *
	 * HONEST LIMITATION: these four values are oracle-GROUNDED (real
	 * hardware carries them, in the exact form used below) but their CAUSAL
	 * effect on our driver -- does adding them actually make
	 * .Display_Video_Apple_COFB bind to screen_base instead of allocating its
	 * heap fallback -- is UNPROVEN by this edit alone. The A/B after this
	 * change (NS_M18_OFCI_DISPLAY=1, Stage-B bridge OFF, checking
	 * ScrnBase == screen_base at the settled desktop) is the load-bearing
	 * confirmer, not this diff.
	 *
	 * All four stay under the existing ofci_display_on() gate AND the
	 * existing honesty guard (screen_base != 0) -- see ofci_display_on() for
	 * the full WHY. Gate-off (or gate-on-but-video-not-up-yet) publishes
	 * EXACTLY what it did before this change (display-type stays "LCD", no
	 * new properties, same log lines) -- byte-identical default boot. */
	const bool display_gate_on = ofci_display_on();
	const uint32 display_fb  = display_gate_on ? screen_base : 0;
	const uint32 display_bpp = display_gate_on ? ofci_bpp_for_apple_mode(VModes[cur_mode].viAppleMode) : 0;
	const bool display_bind_ready = display_gate_on && display_fb != 0 && display_bpp != 0;

	node_add_str(video, "display-type", display_bind_ready ? "NONE" : "LCD");
	node_add_cells(video, "screen", CELL_ONE, 4);
	/* #281/#212: the framebuffer surface the Trampoline probes (address + geometry).
	 * See ofci_display_on() for the full WHY + the honesty guard. All values come
	 * from the video we actually present (screen_base / VModes[cur_mode]); if the
	 * framebuffer is not up yet we publish NOTHING rather than a false address. */
	if (display_gate_on) {
		if (display_bind_ready) {
			node_add_cell32(video, "address",   display_fb);
			node_add_cell32(video, "width",     VModes[cur_mode].viXsize);
			node_add_cell32(video, "height",    VModes[cur_mode].viYsize);
			node_add_cell32(video, "linebytes", VModes[cur_mode].viRowBytes);
			node_add_cell32(video, "depth",     display_bpp);
			/* #328 Stage-C: the three new binding properties (see the block comment above). */
			node_add_cell32(video, "AAPL,gray-page", 1);
			node_add_prop(video, "AAPL,boot-display", NULL, 0, false);
			if (display_device_on) {
				/* Logical BAR addresses parallel assigned-addresses by index;
				 * the guest NDRV uses this pairing to discover resources. */
				if (ati_apertures_on) {
					/* The driver's resource helper pairs these cells with
					 * assigned-addresses by ordinal. The logical BAR0 address
					 * is the visible surface in APER1, while BAR2 is direct. */
					/* Rage6ag's resource helper demonstrably adds
					 * CONFIG_APER_SIZE and its gray-page offset to ordinal
					 * zero. Give it BAR0, not the already-offset scanout;
					 * otherwise it double-applies both and writes outside the
					 * advertised aperture. Plain `address` remains scanout. */
					const uint32_t display_addresses[3] = {
						ati_r100_identity_spike_on()
						    ? PCI_ATI_DISPLAY_BAR0_BASE : display_fb,
						PCI_ATI_DISPLAY_BAR1_BASE,
						PCI_ATI_DISPLAY_BAR2_BASE
					};
					node_add_cellsN(video, "AAPL,address",
					                display_addresses, 3);
				} else if (ati_probe_on) {
					const uint32_t display_addresses[3] = {
						display_fb, 0x82000000u,
						PCI_ATI_DISPLAY_BAR2_BASE
					};
					node_add_cellsN(video, "AAPL,address",
					                display_addresses, 3);
				} else {
					const uint32_t display_addresses[2] = {
						display_fb, 0x82000000u
					};
					node_add_cellsN(video, "AAPL,address",
					                display_addresses, 2);
				}
			} else {
				node_add_cell32(video, "AAPL,address", display_fb);
			}
			/* #328 Stage-C v5: assigned-addresses -- the framebuffer BAR, the
			 * property that actually matters (reg above is just the node's
			 * nominal bus slot). phys.hi = 0x82000000-family: n=1 (non-
			 * relocatable) | ss=10 (32-bit memory space) | device=
			 * DISPLAY_PCI_DEVNUM | function=0 -- the standard PCI attribute
			 * encoding (IEEE1275 PCI bus binding), matching the QEMU
			 * fragments' 0x82000000-family phys.hi cited in the task. phys.lo
			 * = screen_base (display_fb); size = rowBytes*height (the exact
			 * FB byte extent, same arithmetic the_buffer_size elsewhere in
			 * this codebase uses -- not width*height*bpp/8, which can
			 * undercount if the mode pads rows). Gated on display_pci_on
			 * (only meaningful once the node has PCI identity) AND
			 * display_bind_ready (the same honesty guard as every other
			 * geometry cell here: no framebuffer yet -> no BAR, never a
			 * false one). */
			if (display_pci_on) {
				if (display_device_on) {
					/* One fixed firmware assignment, coherent with config
					 * space and the actual mapped scanout aperture.  The
					 * 0xc2 family records non-relocatable, prefetchable memory;
					 * the low byte names BAR0's config register. */
					if (ati_apertures_on) {
						const uint32_t assigned[15] = {
							0xc2000010u | (DISPLAY_PCI_DEVNUM << 11), 0,
							PCI_ATI_DISPLAY_BAR0_BASE, 0,
							ati_probe_bar0_size(),
							0x81000014u | (DISPLAY_PCI_DEVNUM << 11), 0,
							PCI_ATI_DISPLAY_BAR1_BASE, 0,
							PCI_ATI_DISPLAY_BAR1_SIZE,
							0x82000018u | (DISPLAY_PCI_DEVNUM << 11), 0,
							PCI_ATI_DISPLAY_BAR2_BASE, 0,
							ati_probe_bar2_size()
						};
						node_add_cellsN(video, "assigned-addresses",
						                assigned, 15);
					} else if (ati_probe_on) {
						const uint32_t assigned[15] = {
							0xc2000010u | (DISPLAY_PCI_DEVNUM << 11), 0,
							0x81000000u, 0, 0x01000000u,
							0x82000014u | (DISPLAY_PCI_DEVNUM << 11), 0,
							0x82000000u, 0, 0x00001000u,
							0x82000018u | (DISPLAY_PCI_DEVNUM << 11), 0,
							PCI_ATI_DISPLAY_BAR2_BASE, 0,
							ati_probe_bar2_size()
						};
						node_add_cellsN(video, "assigned-addresses",
						                assigned, 15);
					} else {
						const uint32_t assigned[10] = {
							0xc2000010u | (DISPLAY_PCI_DEVNUM << 11), 0,
							0x81000000u, 0, 0x01000000u,
							0x82000014u | (DISPLAY_PCI_DEVNUM << 11), 0,
							0x82000000u, 0, 0x00001000u
						};
						node_add_cellsN(video, "assigned-addresses",
						                assigned, 10);
					}
				} else {
					const uint32_t assigned[5] = {
						0x82000000u | (DISPLAY_PCI_DEVNUM << 11), 0,
						display_fb,
						0, VModes[cur_mode].viRowBytes * VModes[cur_mode].viYsize
					};
					node_add_cellsN(video, "assigned-addresses", assigned, 5);
				}
			}
			fprintf(stderr, "[OFCI] /display: address=0x%08x %ux%u depth=%u linebytes=%u "
			        "display-type=NONE AAPL,gray-page=1 AAPL,boot-display=<> AAPL,address[0]=0x%08x"
			        "%s (from screen_base + VModes[%d])\n", (unsigned)display_fb,
			        (unsigned)VModes[cur_mode].viXsize, (unsigned)VModes[cur_mode].viYsize,
			        (unsigned)display_bpp, (unsigned)VModes[cur_mode].viRowBytes,
				(unsigned)(ati_probe_on && ati_apertures_on &&
				           ati_r100_identity_spike_on()
				               ? PCI_ATI_DISPLAY_BAR0_BASE : display_fb),
				display_pci_on ? (display_device_on
				  ? (ati_apertures_on
				     ? " assigned-addresses=<ATI BAR0 shared VRAM,BAR1 I/O,BAR2 registers>"
				     : (ati_probe_on
				     ? " assigned-addresses=<BAR0 VRAM,BAR1 control,BAR2 ATI census>"
				     : " assigned-addresses=<BAR0 VRAM,BAR1 control>")
				     )
				  : " assigned-addresses=<PCI FB BAR>") : "", cur_mode);
		} else {
			/* Honest gap: no framebuffer yet -> an absent property, never a zero one. */
			fprintf(stderr, "[OFCI] /display: framebuffer not up (screen_base=0x%08x "
			        "mode=0x%x) -- publishing NO address/geometry (an absent property "
			        "beats a false one)\n", (unsigned)display_fb,
			        (unsigned)VModes[cur_mode].viAppleMode);
		}
	}

	/*
	 * Publish SheepShaver's established native display driver on the
	 * authoritative OF/PCI endpoint. It registers a VideoServicesLib VBL
	 * service and owns the existing Native QuickDraw acceleration contract;
	 * BAR0 remains the sole scanout authority.
	 */
	if (display_device_on) {
		if (ati_probe_on) {
			if (ati_r100_identity_spike_on()) {
				/* A primary display needs pre-filesystem runtime scaffolding.
				 * Use only an explicitly supplied Rage6ag PEF: the generic Sheep
				 * NDRV was measured clearing the boot framebuffer to black, while
				 * vendoring ATI's proprietary fragment is not acceptable. */
				node_add_str(video, "model", "ATY,Rage6");
				uint8_t *r100_pef = NULL; uint32_t r100_pef_len = 0;
				if (load_experimental_pef("NS_EXPERIMENTAL_ATI_R100_NDRV",
				                               "ATI-R100-SPIKE", &r100_pef,
				                               &r100_pef_len)) {
					node_add_prop(video, "driver,AAPL,MacOS,PowerPC", r100_pef,
					              (int)r100_pef_len, false);
					struct of_prop *pf = video->props;
					while (pf && pf->next) pf = pf->next;
					if (pf) pf->owned = true;
					fprintf(stderr, "[ATI-R100-SPIKE] user-supplied PPC PEF: authored "
					        "ATY,Rage6ag@%x model=ATY,Rage6 PCI=1002:5144 "
					        "with %u bytes; R100 BAR geometry active, unknown BAR2 "
					        "registers retain bounded census behavior\n",
					        (unsigned)DISPLAY_PCI_DEVNUM, (unsigned)r100_pef_len);
				} else {
					fprintf(stderr, "[ATI-R100-SPIKE] identity only: authored "
					        "ATY,Rage6ag@%x model=ATY,Rage6 PCI=1002:5144; "
					        "no user NDRV; compatible withheld, R100 BAR geometry active, "
					        "unknown BAR2 registers retain bounded census behavior\n",
					        (unsigned)DISPLAY_PCI_DEVNUM);
				}
			} else if (ati_rage128ps_identity_spike_on()) {
				/* The PF/Ps identity matches a real Apple OEM ROM, the stock 9.2.2
				 * disk fragment, and the current Rage128Pro BAR family. Require the
				 * user-owned PEF so this control cannot silently fall back to Sheep's
				 * synthetic driver or vendor ATI code in the repository. */
				node_add_str(video, "model", "ATY,Rage128Pro");
				/* These four strings come verbatim from OEM ROM 113-63001-110.
				 * The separate ATI/OpenGL accelerators match the firmware identity,
				 * not merely PCI 1002:5046; omitting it lets the 2D NDRV attach while
				 * making a missing 3D renderer look like a PM4 decoder failure.
				 * Numeric ATY,Flags/ATY,Status remain absent until measured. */
				node_add_str(video, "compatible", "ATY,Rage128Ps");
				node_add_str(video, "ATY,Rom#", "113-63001-110");
				node_add_str(video, "ATY,Card#", "109-63000-00");
				node_add_str(video, "ATY,Fcode", "1.70");
				uint8_t *ps_pef = NULL; uint32_t ps_pef_len = 0;
				if (load_experimental_pef("NS_EXPERIMENTAL_ATI_RAGE128PS_NDRV",
				                               "ATI-RAGE128PS-SPIKE", &ps_pef,
				                               &ps_pef_len)) {
					node_add_prop(video, "driver,AAPL,MacOS,PowerPC", ps_pef,
					              (int)ps_pef_len, false);
					struct of_prop *pf = video->props;
					while (pf && pf->next) pf = pf->next;
					if (pf) pf->owned = true;
					fprintf(stderr, "[ATI-RAGE128PS-SPIKE] user NDRV: authored "
					        "ATY,Rage128Ps@%x model=ATY,Rage128Pro PCI=1002:5046 "
					        "with %u-byte PowerPC PEF; Rage128Pro BAR/MMIO retained\n",
					        (unsigned)DISPLAY_PCI_DEVNUM, (unsigned)ps_pef_len);
				} else {
					fprintf(stderr, "[ATI-RAGE128PS-SPIKE] identity only: authored "
					        "ATY,Rage128Ps@%x model=ATY,Rage128Pro PCI=1002:5046; "
					        "OEM ROM identity strings published; no user NDRV\n",
					        (unsigned)DISPLAY_PCI_DEVNUM);
				}
			} else {
			/*
			 * An archived capture attributed to an ATI iMac configuration
			 * joins ATY,Rage128Pk to PCI 1002:5052,
			 * and the active ATI Driver Update contains a fragment with that
			 * exact DriverDescription identity. Withhold the inline Sheep
			 * NDRV only in this probe: otherwise its guaranteed per-node
			 * binding would mask whether the disk fragment is selected.
			 *
			 * This is an identity/attachment experiment, not an ATI model.
			 * BAR0 still names NewSheep's real 16 MiB scanout and BAR1 still
			 * names its existing control device. BAR2 is a non-destructive
			 * traffic census because the live driver was measured selecting
			 * config register 0x18; it supplies no ATI register semantics.
			 */
			node_add_str(video, "model", "ATY,Rage128Pro");
			fprintf(stderr, "[ATI-PROBE] authored ATY,Rage128Pk@%x name/model "
			        "and 1002:5052 PCI identity; compatible withheld because "
			        "its real bytes are unmeasured; inline Sheep NDRV withheld; "
			        "BAR2 is capture-only pending measured driver traffic\n",
			        (unsigned)DISPLAY_PCI_DEVNUM);
			}
		} else if (MachineSheepStationDisplayEnabled()) {
			/* Opt-in SheepStation Display identity (NS_SHEEPSTATION_DISPLAY=1).
			 * Keep PCI 1234:1111, BAR0/BAR1 layout, OpenPIC 0x1d VBL routing, and
			 * the generated native NDRV unchanged so stock Mac OS 9.2.2 driver
			 * matching and scanout keep working while guest NameRegistry sees a
			 * distinct model and versioned capability record advertising only
			 * implemented features. */
			static const char SHEEPSTATION_DISPLAY_COMPAT[] =
			        "SheepStation,Display\0NewSheep,Display";
			const bool accel_probe = MachineSheepStationDisplayAccelProbeEnabled();
			const bool accel_2d = MachineSheepStationDisplayAccelEnabled();
			const uint32_t features =
			        NS_SHEEPSTATION_DISPLAY_CAP_SCANOUT_BAR0 |
			        NS_SHEEPSTATION_DISPLAY_CAP_VBL_IRQ_BAR1 |
			        (accel_probe ? NS_SHEEPSTATION_DISPLAY_CAP_NQD_PROBE : 0u) |
			        (accel_2d ? NS_SHEEPSTATION_DISPLAY_CAP_NQD_2D : 0u);
			const uint32_t caps_cells[NS_SHEEPSTATION_DISPLAY_CAPS_CELLS] = {
				NS_SHEEPSTATION_DISPLAY_CAPS_MAGIC,
				NS_SHEEPSTATION_DISPLAY_CAPS_VERSION_1,
				features,
				NS_DISPLAY_VERSION
			};
			node_add_prop(video, "compatible", SHEEPSTATION_DISPLAY_COMPAT,
			              (int)sizeof(SHEEPSTATION_DISPLAY_COMPAT), false);
			node_add_str(video, "model", NS_SHEEPSTATION_DISPLAY_MODEL);
			node_add_cellsN(video, NS_SHEEPSTATION_DISPLAY_CAPS_PROP, caps_cells,
			                (int)NS_SHEEPSTATION_DISPLAY_CAPS_CELLS);
			node_add_prop(video, "driver,AAPL,MacOS,PowerPC", video_ndrv_blob(),
			              (int)sizeof(sheep_video_ndrv), false);
			fprintf(stderr, "[DISPLAY-DEVICE] authored authoritative video@e with "
			        "%u-byte Sheep native NDRV, BAR0 VRAM, BAR1 control, and "
			        "PCI INTA -> OpenPIC source 0x1d\n",
			        (unsigned)sizeof(sheep_video_ndrv));
			fprintf(stderr, "[SHEEPSTATION-DISPLAY] authored OF identity on video@e: "
			        "model=%s caps_version=1.0 features=0x%08x control_abi=0x%08x "
			        "accel=%s\n",
			        NS_SHEEPSTATION_DISPLAY_MODEL, (unsigned)features,
			        (unsigned)NS_DISPLAY_VERSION,
			        MachineSheepStationDisplayAccelName(
			                MachineSheepStationDisplayAccelMode()));
		} else {
			node_add_str(video, "compatible", "NewSheep,Display");
			node_add_str(video, "model", "NewSheep Virtual Display");
			node_add_prop(video, "driver,AAPL,MacOS,PowerPC", video_ndrv_blob(),
			              (int)sizeof(sheep_video_ndrv), false);
			fprintf(stderr, "[DISPLAY-DEVICE] authored authoritative video@e with "
			        "%u-byte Sheep native NDRV, BAR0 VRAM, BAR1 control, and "
			        "PCI INTA -> OpenPIC source 0x1d\n",
			        (unsigned)sizeof(sheep_video_ndrv));
		}
	} else if (ofci_cofb_parcel_on()) {
		node_add_str(video, "compatible", "cofb");
		uint8_t *cofb_pef = NULL; uint32_t cofb_len = 0;
		if (extract_cofb_display_driver_parcel(&cofb_pef, &cofb_len)) {
			node_add_prop(video, "driver,AAPL,MacOS,PowerPC", cofb_pef, (int)cofb_len, false);
			struct of_prop *pf = video->props; while (pf && pf->next) pf = pf->next;
			if (pf) pf->owned = true;   /* free the PEF at teardown */
			fprintf(stderr, "[COFB-PARCEL] authored /display 'driver,AAPL,MacOS,PowerPC' "
			        "(%u-byte COFB ndrv PEF) + compatible='cofb' into the OF device tree\n", cofb_len);
		}
	}

	/* #2670 B2: with the GMAC function modelled, the network device lives at
	 * /pci@f2000000/ethernet@d (as on QEMU and on real Core99 machines, where it
	 * is a PCI child). The root placeholder below has no device behind it; keep
	 * it only when the gate is off, so the ROM never sees two network nodes and
	 * the gate-off tree stays byte-identical. */
	if (!ofci_gmac_on()) {
		struct of_node *eth = node_add_child(root, node_new(ctx, "ethernet"));
		node_add_str(eth, "name", "ethernet");
		node_add_str(eth, "device_type", "network");
		/* #212/#235 Track-2 fidelity carrier (NS_M18_OFCI_COMPAT_DRIVERS sub-gate, still default-OFF): GMAC
		 * ethernet compatible — Parcelfile L100 (a=gmac b=network) attaches
		 * lanLib,AAPL,MacOS,PowerPC (gmac_lanLib). Faithful for PowerMac3,1 Sawtooth
		 * (built-in UniNorth GMAC); cross-machine confirmed (real PowerMac3,1 dump +
		 * independent PowerBook6,4 capture, #234). This is a driver-family (lanLib)
		 * fragment, not a pef,prepare carrier, and NOT a #201 lever (#201 closed via
		 * the unrelated #80 heap-init patch, PR #251/#252). DRIVER sub-gate
		 * (default-OFF): see ofci_compat_drivers_on() for the PEF-load crash. */
		if (ofci_compat_drivers_on())
			node_add_str(eth, "compatible", "gmac");
		node_add_cells(eth, "AAPL,interrupts", IRQ_ENET, 4);    /* GMAC 0x1c */
		node_add_cell32(eth, "interrupt-parent", pic->phandle);
	}

	/* ADV-1 unit-address-sensitivity scaffolding (S2a-impl adversary fix #2):
	 * two same-name siblings differing ONLY by unit address. An addressed query
	 * (disk@1) must resolve the RIGHT sibling; an omit query (disk) the first. */
	struct of_node *scratch = node_add_child(root, node_new(ctx, "scratch"));
	node_add_str(scratch, "name", "scratch");
	struct of_node *disk0 = node_add_child(scratch, node_new(ctx, "disk@0"));
	node_add_str(disk0, "name", "disk");
	struct of_node *disk1 = node_add_child(scratch, node_new(ctx, "disk@1"));
	node_add_str(disk1, "name", "disk");

	/* --- OF /chosen instance-handle contract (S2b memory-map fidelity) -------
	 * The CHRP Trampoline obtains the memory / mmu / console INSTANCE handles
	 * from /chosen (getprop "memory"/"mmu"/"stdin"/"stdout"), then does
	 * instance-to-package on the memory ihandle and getprop "reg" off the
	 * resulting phandle to drive its /memory range-coalesce/relocation loop.
	 * Without these properties getprop(/chosen,"memory")=-1 leaves the producer's
	 * ihandle = 0, so instance-to-package(0)=0 and getprop(0,"reg")=-1; the loop
	 * then reads count = 0xffffffff and walks its output cursor off mapped RAM
	 * (SIGSEGV in MacOS.elf at 0x2026e0). Publish a real /mmu package node + open
	 * memory/mmu/console instances and wire their ihandles into /chosen. */
	struct of_node *mmu = node_add_child(root, node_new(ctx, "mmu"));
	node_add_str(mmu, "name", "mmu");
	node_add_str(mmu, "device_type", "mmu");

	of_ihandle ih_memory  = ihandle_open(ctx, memory);
	of_ihandle ih_mmu     = ihandle_open(ctx, mmu);
	of_ihandle ih_console = ihandle_open(ctx, escc);
	node_add_ihandle(chosen, "memory", ih_memory);
	node_add_ihandle(chosen, "mmu",    ih_mmu);
	node_add_ihandle(chosen, "stdin",  ih_console);
	node_add_ihandle(chosen, "stdout", ih_console);

	/* /chosen nvram + interrupt-controller ihandles (PR #211, #212, #194).
	 * of-audit MED completeness gaps: the ROM getprops these off /chosen and
	 * instance-to-packages them to reach the nvram / PIC package. Both packages
	 * already exist above (nvram = mac-io child; pic = interrupt-controller@40000).
	 * See ofci_chosen_ihandles_on() for full rationale + value source. rtc is
	 * intentionally NOT served (0 measured getprop hits — would be forged shape). */
	if (firmware_nvram || ofci_chosen_ihandles_on()) {
		of_ihandle ih_nvram = ihandle_open(ctx, nvram);
		node_add_ihandle(chosen, "nvram", ih_nvram);

		/* #284: /chosen "interrupt-controller" is a PHANDLE, not an ihandle.
		 *
		 * MEASURED (NS_M18_OFCI_OFCI_TRACE, clean HEAVY boot 2026-07-14): the ROM
		 * does NOT instance-to-package this value. It consumes it DIRECTLY as a
		 * phandle, on the very next call:
		 *
		 *   getprop(/chosen, "interrupt-controller") -> 4 bytes (our ihandle = 5)
		 *   getprop(ph=0x5,  "compatible")           -> -1  NOT FOUND
		 *
		 * ph=5 is not the PIC package, so the ROM cannot identify its interrupt
		 * controller -- and it then never programs it. The PIC's per-source dump
		 * shows the consequence exactly: VIA/Cuda source 0x19 raises 3561x in a
		 * 60s boot (59.35 Hz, the real guest-driven tick) while the PIC sits at
		 * ivpr=MASKED, idr=0 (no target), ctpr=15 -- all reset defaults, with
		 * reads=0 writes=0. A real 60 Hz interrupt, dropped by an interrupt
		 * controller nobody ever configured. This is the root of #284, and it is
		 * ours: POKE #14/#19 and the synthetic 0x3f source were all compensating
		 * for it.
		 *
		 * WHY THIS WAY: the ROM's own behaviour is the oracle -- it getprops the
		 * cell and immediately uses it as a phandle. node_add_cell32(pic->phandle)
		 * is the same spelling every "interrupt-parent" in this tree already uses
		 * (escc/cuda/ata/eth above), so the PIC is now named identically from
		 * /chosen and from its children.
		 *
		 * ALTERNATIVES REJECTED: (a) keep the ihandle and also serve getprop on
		 * ihandle values -- forges a phandle/ihandle conflation the ROM never asks
		 * for; (b) publish both -- a property has one value.
		 *
		 * SCOPE: nvram is left an ihandle: it is a separate consumer and its
		 * instance-to-package path is NOT falsified by this measurement. Do not
		 * "fix" it without the same evidence.
		 *
		 * Default-OFF pending the A/B (does the ROM now write the PIC?). Flip to
		 * default-ON only with `make e2e` green. Gate: NS_M18_OFCI_IC_PHANDLE=1. */
		if (ofci_ic_phandle_on()) {
			node_add_cell32(chosen, "interrupt-controller", pic->phandle);
			fprintf(stderr, "[OFCI-IC] /chosen interrupt-controller = PHANDLE 0x%x "
			        "(#284: was an ihandle the ROM used as a phandle)\n",
			        (unsigned)pic->phandle);
		} else {
			of_ihandle ih_pic = ihandle_open(ctx, pic);
			node_add_ihandle(chosen, "interrupt-controller", ih_pic);
		}
	}

	if (core99_g4) {
		if (gpio)
			node_add_cell32(cpu0, "gpio-parent", gpio->phandle);
		node_add_cell32(cpu0, "soft-reset", kCore99GpioSoftResetCpu0);
		node_add_cell32(cpu0, "timebase-enable", kCore99GpioTimebaseEnable);
		node_add_cell32(cpu0, "cpu-interrupt-enable", kCore99GpioCpuIntEnable);

		struct of_node *unin = node_add_child(root, node_new(ctx, "uni-n@f8000000"));
		node_add_str(unin, "name", "uni-n");
		node_add_str(unin, "device_type", "memory-controller");
		node_add_str(unin, "compatible", "uni-north");
		node_add_str(unin, "model", "AAPL,UniNorth");
		node_add_cells(unin, "reg", REG_UNINORTH, sizeof(REG_UNINORTH));
		node_add_cells(unin, "#address-cells", CELL_ONE, 4);
		node_add_cells(unin, "#size-cells", CELL_ONE, 4);
		node_add_cell32(unin, "device-rev", kCore99UniNorthDeviceRev);
		node_add_str(aliases, "uni-n", "/uni-n@f8000000");

		fprintf(stderr, "[OFCI-CORE99-G4] published /uni-n@f8000000 (rev=%u) + "
		        "cpu0{state=running,gpio-parent=0x%x,soft-reset=0x%x,"
		        "timebase-enable=0x%x,cpu-interrupt-enable=0x%x} + mac-io/gpio@50\n",
		        kCore99UniNorthDeviceRev,
		        gpio ? (unsigned)gpio->phandle : 0u,
		        kCore99GpioSoftResetCpu0,
		        kCore99GpioTimebaseEnable,
		        kCore99GpioCpuIntEnable);
	}

	disk_serve_selftest();   /* #194 L1 gate; self-guards on NS_M18_DISK_SELFTEST */
	return ctx;
}

of_ci_context *of_ci_create_core99(void)
{
	return create_core99_impl(MachineIsLaptop(), false);
}

of_ci_context *of_ci_create_core99_for_form(bool is_laptop,
                                            bool firmware_nvram,
                                            bool raw_nvram)
{
	return create_core99_impl(is_laptop, firmware_nvram, raw_nvram);
}

static of_ci_context *create_nvram(const of_nvram_backend *backend, bool legacy, bool raw_nvram = false) {
    if (!backend || !backend->owner || !backend->snapshot || !backend->prepare ||
        !backend->persist || !backend->finish || !backend->acknowledge ||
        !backend->dispose || !backend->execute) return NULL;
    of_ci_context *ctx = create_core99_impl(MachineIsLaptop(), !legacy || raw_nvram, raw_nvram);
    if (!ctx) return NULL;
    ctx->nvram = (of_nvram_state *)calloc(1, sizeof(of_nvram_state));
    if (!ctx->nvram) { of_ci_destroy(ctx); return NULL; }
    ctx->nvram->backend = *backend;
    ctx->nvram->legacy = legacy;
    ctx->nvram->node = node_by_phandle(ctx->root, of_dt_finddevice(ctx,
        legacy && !raw_nvram ? "/pci/mac-io/nvram" : "/nvram"));
    if (!ctx->nvram->node) { of_ci_destroy(ctx); return NULL; }
    return ctx;
}
of_ci_context *of_ci_create_core99_nvram(const of_nvram_backend *backend) {
    return create_nvram(backend, false);
}
of_ci_context *of_ci_create_core99_nvram_legacy(const of_nvram_backend *backend) {
    return create_nvram(backend, true);
}
of_ci_context *of_ci_create_core99_nvram_legacy_wire(const of_nvram_backend *backend) {
    return create_nvram(backend, true, true);
}
bool of_ci_has_legacy_nvram(const of_ci_context *ctx) {
    return ctx && ctx->nvram && ctx->nvram->legacy;
}
bool of_ci_legacy_nvram_instance(const of_ci_context *ctx, of_ihandle ih) {
    return of_ci_has_legacy_nvram(ctx) && ih >= 1 && ih <= (unsigned)ctx->n_ihandles &&
        ctx->ihandles[ih-1] == ctx->nvram->node;
}

of_ci_context *of_ci_create_core99_nvram_attachment(const of_nvram_backend *backend) {
    of_ci_context *ctx=of_ci_create_core99_nvram(backend);
    if(ctx) ctx->nvram->attachment=true;
    return ctx;
}
bool of_ci_has_nvram_attachment(const of_ci_context *ctx) {
    return ctx && ctx->nvram && ctx->nvram->attachment;
}
bool of_ci_requires_strict_memory(const of_ci_context *ctx) {
    return ctx && ctx->nvram && !ctx->nvram->attachment && !ctx->nvram->legacy;
}
bool of_ci_nvram_can_seal(const of_ci_context *ctx) {
    return ctx && ctx->nvram && !ctx->nvram->terminal && !ctx->nvram->active && !ctx->nvram->faulted && !ctx->nvram->marshalling;
}

void of_ci_destroy(of_ci_context *ctx)
{
	if (!ctx) return;
    if (ctx->nvram) {
        /* A caller must drain the invocation/executor before destruction. */
        if (ctx->nvram->active) of_ci_nvram_deliver(ctx, false);
        free(ctx->nvram);
    }
	node_free(ctx->root);
	free(ctx);
}

/* ---------------------------------------------------------------------- */
/* Packed "PMR&" device-tree serializer (NS_M18 D2 / #112)                 */
/* ---------------------------------------------------------------------- */
/*
 * Serialize this context's Core99 device tree into the NewWorld packed
 * "PMR&BGsTree" blob the in-ROM 68k OF->NameRegistry importer walks (proven
 * reached by D0; format DISASM-proven, docs/newworld-boot/PACKED-DEVICE-TREE-
 * FORMAT.md + agent-memory d2_packed_dt_node_header_resolved.md):
 *
 *   bytes 0x00 : "PMR&BGsTree\0" (12 bytes); root node at +0x0C.
 *                DeviceTreeBase = blobBase + 0x0C (points AT the root node).
 *   NODE hdr   : 12 bytes, three u32 BIG-ENDIAN SELF-RELATIVE offsets
 *                +0x00 peerOffset  (next sibling = node + [+0], 0 = none)
 *                +0x04 childOffset (first child  = node + [+4], 0 = none)
 *                +0x08 propOffset  (first prop   = node + [+8], 0 = none)
 *   PROP rec   : u32 recordLength (= stride to next; a u32 0 ends the list)
 *                char name[32] (null-pad); u32 valueLength; value[] padded to
 *                keep recordLength 4-aligned. recordLength = 4+32+4+roundup4(len).
 *
 * Self-relative links make the blob position-independent, so it may be copied
 * verbatim to any guest address. Returns total byte length (incl. magic) or 0
 * if it does not fit in `cap` (or on bad input).
 */
static inline void put_be32(uint8_t *b, uint32_t off, uint32_t v)
{
	b[off + 0] = (uint8_t)(v >> 24);
	b[off + 1] = (uint8_t)(v >> 16);
	b[off + 2] = (uint8_t)(v >> 8);
	b[off + 3] = (uint8_t)(v);
}

/* Serialize node `n` + its whole subtree contiguously starting at byte offset
 * `at`. Returns the next free offset, or 0 on overflow (0 is never a valid
 * "next": the root starts at 0x0C and every node is >= 12 bytes, so a 0 return
 * unambiguously signals a capacity overflow). The parent patches each node's
 * peerOffset (+0x00) when it lays out the following sibling. */
static uint32_t serialize_subtree(uint8_t *buf, uint32_t cap, uint32_t at,
                                  struct of_node *n)
{
	if (at + 12 > cap) return 0;
	uint32_t node_off = at;
	put_be32(buf, node_off + 0, 0);   /* peer  — parent patches */
	put_be32(buf, node_off + 4, 0);   /* child — patched below  */
	put_be32(buf, node_off + 8, 0);   /* prop  — patched below  */
	uint32_t cur = node_off + 12;

	/* --- property records (chained by recordLength, u32 0 terminator) --- */
	if (n->props) {
		put_be32(buf, node_off + 8, 12);  /* propOffset (self-rel) = 12 */
		for (struct of_prop *p = n->props; p; p = p->next) {
			uint32_t vlen   = (p->len > 0) ? (uint32_t)p->len : 0;
			uint32_t padded = (vlen + 3u) & ~3u;
			uint32_t reclen = 4 + 32 + 4 + padded;
			if (cur + reclen > cap) return 0;
			put_be32(buf, cur + 0x00, reclen);
			/* name[32], null-padded (caller pre-zeroed the buffer) */
			size_t nl = p->name ? strlen(p->name) : 0;
			if (nl > 31) nl = 31;
			if (nl) memcpy(buf + cur + 0x04, p->name, nl);
			put_be32(buf, cur + 0x24, vlen);
			if (vlen && p->data) memcpy(buf + cur + 0x28, p->data, vlen);
			cur += reclen;
		}
		if (cur + 4 > cap) return 0;
		put_be32(buf, cur, 0);            /* end-of-property-list terminator */
		cur += 4;
	}

	/* --- children (first via childOffset, rest via prev sibling's peer) --- */
	uint32_t prev_child = 0;
	for (struct of_node *c = n->child; c; c = c->sibling) {
		uint32_t child_off = cur;
		if (prev_child == 0)
			put_be32(buf, node_off + 4, child_off - node_off);    /* childOffset */
		else
			put_be32(buf, prev_child + 0, child_off - prev_child); /* peerOffset  */
		cur = serialize_subtree(buf, cap, child_off, c);
		if (cur == 0) return 0;
		prev_child = child_off;
	}
	return cur;
}

size_t of_ci_serialize_packed(of_ci_context *ctx, uint8_t *out, size_t cap)
{
	if (!ctx || !ctx->root || !out || cap < 12) return 0;
	memset(out, 0, cap);
	static const char MAGIC[12] =
		{ 'P','M','R','&','B','G','s','T','r','e','e','\0' };
	memcpy(out, MAGIC, 12);
	uint32_t end = serialize_subtree(out, (uint32_t)cap, 0x0c, ctx->root);
	if (end == 0) return 0;            /* overflow */
	return (size_t)end;
}

/* Set the /memory reg SIZE cell (and the mirrored mem_size) to the real guest
 * RAMSize. The base cell (0x10000000 template hi byte) is left as the DT shape;
 * only the low 32-bit size word is written, big-endian. */
void of_ci_set_memory_size(of_ci_context *ctx, uint32_t ram_size)
{
	if (!ctx) return;
	ctx->mem_size = ram_size;
	ctx->reg_memory[4] = (uint8_t)(ram_size >> 24);
	ctx->reg_memory[5] = (uint8_t)(ram_size >> 16);
	ctx->reg_memory[6] = (uint8_t)(ram_size >> 8);
	ctx->reg_memory[7] = (uint8_t)(ram_size);
}

/* Retarget the claim bump-allocator arena. base/limit are guest-physical;
 * limit==0 means unbounded. Honors NS_M18_CLAIM_BASE (hex) as an override. */
void of_ci_set_claim_arena(of_ci_context *ctx, uint32_t base, uint32_t limit)
{
	if (!ctx) return;
	const char *env = MachineClaimBaseRaw();
	if (env && *env) base = (uint32_t)strtoul(env, NULL, 0);
	ctx->claim_base = ctx->claim_next = base;
	ctx->claim_limit = limit;
}

void of_ci_set_shim_entry(of_ci_context *ctx, uint32_t shim_entry)
{
	if (ctx) ctx->shim_entry = shim_entry;
}

static uint8_t chrp_nvram_header_checksum(const uint8_t hdr[16])
{
	unsigned sum = 0;
	for (size_t i = 0; i < 16; ++i) {
		if (i == 1) continue;
		sum += hdr[i];
		sum = (sum & 0xffu) + (sum >> 8);
	}
	return (uint8_t)sum;
}

static bool extract_common_boot_device(const uint8_t logical[8192],
                                       char *out, size_t cap)
{
	if (!logical || !out || cap < 2) return false;
	out[0] = '\0';
	size_t at = 0;
	while (at < 8192) {
		if (at + 16 > 8192) return false;
		const uint8_t *hdr = logical + at;
		const size_t size = (size_t)(((unsigned)hdr[2] << 8) | hdr[3]) * 16u;
		if (size < 16 || at + size > 8192) return false;
		if (chrp_nvram_header_checksum(hdr) != hdr[1]) return false;
		if (hdr[0] == 0x70 &&
		    memcmp(hdr + 4, "common\0\0\0\0\0\0", 12) == 0) {
			/* Mac OS 9.2.2 Startup Disk writes a leading 0x00 byte at payload
			 * offset 0 followed by NUL-separated key=value Open Firmware vars.
			 * Skip leading/repeated NUL bytes and take the last non-empty
			 * boot-device= entry within this partition. */
			const uint8_t *p = hdr + 16;
			const uint8_t *end = hdr + size;
			bool found = false;
			while (p < end) {
				while (p < end && *p == 0) ++p;
				if (p >= end) break;
				const uint8_t *e = p;
				while (e < end && *e != 0) ++e;
				const size_t len = (size_t)(e - p);
				static const char prefix[] = "boot-device=";
				const size_t plen = sizeof(prefix) - 1;
				if (len > plen && memcmp(p, prefix, plen) == 0) {
					const size_t vlen = len - plen;
					if (vlen < cap) {
						memcpy(out, p + plen, vlen);
						out[vlen] = '\0';
						found = true;
					} else {
						/* Fail closed on an overlong value rather than
						 * silently truncating a device path. */
						out[0] = '\0';
						return false;
					}
				}
				p = e;
			}
			return found;
		}
		at += size;
	}
	return false;
}

static bool match_of_path_component(const char **cursor, const char *name)
{
	const char *p = *cursor;
	if (*p != '/') return false;
	++p;
	const size_t nlen = strlen(name);
	if (strncmp(p, name, nlen) != 0) return false;
	p += nlen;
	if (*p == '@') {
		++p;
		const char *u0 = p;
		while ((*p >= '0' && *p <= '9') ||
		       (*p >= 'a' && *p <= 'f') ||
		       (*p >= 'A' && *p <= 'F') ||
		       *p == ',') {
			++p;
		}
		if (p == u0) return false;
	}
	if (*p != '/') return false;
	*cursor = p;
	return true;
}

/* Parse a Core99 Open Firmware ata-3 boot-device path such as the one Mac OS
 * 9.2.2 Startup Disk writes to NVRAM common:
 *   "/pci@f2000000/mac-io@0/ata-3@f3020000/@1:6,\\:tbxi"
 * Accepts bare or unit-addressed pci/mac-io/ata-3 ancestors and an optional
 * terminal node name ("", "ata-disk", "atapi-disk", "disk", "cdrom") before
 * "@<0|1>:<1..255>[,...]".  Deliberately bounded to the modeled Core99 ata-3
 * controller; non-ata-3 values (e.g. Network Disk "enet:...") fail closed. */
static bool parse_core99_ata3_boot_device(const char *raw,
                                          unsigned *unit_out,
                                          unsigned *part_out,
                                          of_ata_dev_kind *named_kind_out)
{
	if (!raw || !unit_out || !part_out || !named_kind_out) return false;
	const char *p = raw;
	if (!match_of_path_component(&p, "pci")) return false;
	if (!match_of_path_component(&p, "mac-io")) return false;
	if (!match_of_path_component(&p, "ata-3")) return false;
	if (*p != '/') return false;
	++p;

	const char *at = strchr(p, '@');
	if (!at) return false;
	const size_t tlen = (size_t)(at - p);
	of_ata_dev_kind named_kind = OF_ATA_DEV_NONE;
	if (tlen == 0) {
		named_kind = OF_ATA_DEV_NONE;
	} else if (tlen == 8 && memcmp(p, "ata-disk", 8) == 0) {
		named_kind = OF_ATA_DEV_DISK;
	} else if (tlen == 10 && memcmp(p, "atapi-disk", 10) == 0) {
		named_kind = OF_ATA_DEV_ATAPI;
	} else if (tlen == 4 && memcmp(p, "disk", 4) == 0) {
		named_kind = OF_ATA_DEV_NONE;
	} else if (tlen == 5 && memcmp(p, "cdrom", 5) == 0) {
		named_kind = OF_ATA_DEV_ATAPI;
	} else {
		return false;
	}

	p = at + 1;
	if (*p != '0' && *p != '1') return false;
	const unsigned unit = (unsigned)(*p - '0');
	++p;
	if (*p != ':') return false;
	++p;

	unsigned part = 0;
	unsigned digits = 0;
	while (*p >= '0' && *p <= '9') {
		if (++digits > 3) return false;
		part = part * 10u + (unsigned)(*p - '0');
		++p;
	}
	if (digits == 0 || part == 0 || part > 255u) return false;
	if (*p != '\0' && *p != ',') return false;

	*unit_out = unit;
	*part_out = part;
	*named_kind_out = named_kind;
	return true;
}

bool of_ci_apply_nvram_boot_device(of_ci_context *ctx,
                                   const of_ata_bus_topology *topology, bool guest_restart)
{
	/* Only applies when native NVRAM is attached and the normal ATA/ATAPI
	 * /chosen/bootpath lane is active (not .Disk HLE StartLib mode, and not
	 * zero-placeholder mode without NS_M18_DISK_BOOTDEV). */
	if (!ctx || !ctx->nvram || !ctx->nvram->backend.snapshot || !topology)
		return false;
	if (!disk_bootdev_on() || of_ci_ii_boot_disk_startlib_on())
		return false;

	uint8_t logical[8192];
	if (ctx->nvram->backend.snapshot(ctx->nvram->backend.owner, logical) != 0)
		return false;

	char raw[256];
	if (!extract_common_boot_device(logical, raw, sizeof(raw)))
		return false;

	unsigned unit = 0, part = 0;
	of_ata_dev_kind named_kind = OF_ATA_DEV_NONE;
	if (!parse_core99_ata3_boot_device(raw, &unit, &part, &named_kind)) {
		fprintf(stderr,
		        "[OF-BOOTDEV] ignoring unsupported NVRAM boot-device='%s'; "
		        "keeping static bootpath\n", raw);
		return false;
	}
	/* Setup changes ATA unit order between installer and installed launches.
	 * StartLib saves a kindless unit, not a durable disk identity. Keep this
	 * policy explicit: normal Macs retain their existing Startup Disk behavior.
	 * This only retains the launcher path; it neither validates a System Folder
	 * nor modifies the guest-owned NVRAM selection. */
	const char *startup = getenv("NS_OS93_STARTUP");
	const bool stale_installed = startup && strcmp(startup, "installed") == 0 &&
	    named_kind == OF_ATA_DEV_NONE && unit == 1 && part == 6;
	const bool installer_cold_disk = startup && strcmp(startup, "installer") == 0 &&
	    !guest_restart && (named_kind == OF_ATA_DEV_DISK ||
	    (named_kind == OF_ATA_DEV_NONE && part != 8));
	if (stale_installed || installer_cold_disk) {
		fprintf(stderr, "[OF-BOOTDEV] ignoring setup NVRAM boot-device='%s' "
		        "startup=%s restart=%u; keeping static bootpath\n",
		        raw, startup, (unsigned)guest_restart);
		return false;
	}
	const of_ata_dev_kind live_kind = topology->unit[unit];
	if (live_kind == OF_ATA_DEV_NONE ||
	    (named_kind != OF_ATA_DEV_NONE && named_kind != live_kind)) {
		fprintf(stderr,
		        "[OF-BOOTDEV] ignoring NVRAM boot-device='%s' "
		        "(ata-3 unit %u unavailable or mismatched; live=%u); "
		        "keeping static bootpath\n",
		        raw, unit, (unsigned)live_kind);
		return false;
	}

	const char *driver_node =
	    (live_kind == OF_ATA_DEV_ATAPI) ? "atapi-disk" : "ata-disk";
	char translated[96];
	const int n = snprintf(translated, sizeof(translated),
	                       "/pci/mac-io/ata-3/%s@%u:%u",
	                       driver_node, unit, part);
	if (n <= 0 || (size_t)n >= sizeof(translated))
		return false;

	of_phandle chosen_ph = of_dt_finddevice(ctx, "/chosen");
	struct of_node *chosen = node_by_phandle(ctx->root, chosen_ph);
	if (!chosen) return false;
	struct of_prop *bp = NULL;
	for (struct of_prop *p = chosen->props; p; p = p->next) {
		if (strcmp(p->name, "bootpath") == 0) {
			bp = p;
			break;
		}
	}
	if (!bp) return false;

	char *copy = (char *)malloc((size_t)n + 1u);
	if (!copy) return false;
	memcpy(copy, translated, (size_t)n + 1u);
	if (bp->owned) free((void *)bp->data);
	bp->data = copy;
	bp->len = n + 1;
	bp->owned = true;
	fprintf(stderr,
	        "[OF-BOOTDEV] /chosen bootpath from NVRAM common boot-device='%s' -> '%s'\n",
	        raw, translated);
	return true;
}

void of_ci_set_guest_ram_bounds(of_ci_context *ctx, const uint8_t *host_base,
                                size_t size)
{
	if (!ctx) return;
	if (!host_base || size == 0 || (uintptr_t)host_base > UINTPTR_MAX - size) {
		ctx->guest_ram_base = NULL;
		ctx->guest_ram_size = 0;
		return;
	}
	ctx->guest_ram_base = host_base;
	ctx->guest_ram_size = size;
}

/* Compute bytes remaining from `ptr` to the end of the configured guest RAM
 * window. Technical: compares uintptr_t against [base, base + size) without
 * pointer-subtraction UB or address-space wrap. Plain terms: prevents a guest
 * buffer pointer near the end of RAM from reading or writing past RAM end.
 * When guest_ram_base is NULL (standalone host tests without a configured flat
 * RAM window), returns true with *avail = SIZE_MAX; per-service caps still apply. */
static bool guest_ram_avail(const of_ci_context *ctx, const void *ptr,
                            size_t *avail)
{
	if (!ctx || !ctx->guest_ram_base) {
		*avail = SIZE_MAX;
		return true;
	}
	uintptr_t base = (uintptr_t)ctx->guest_ram_base;
	size_t size = ctx->guest_ram_size;
	if (size == 0 || base > UINTPTR_MAX - size || !ptr) {
		*avail = 0;
		return false;
	}
	uintptr_t p = (uintptr_t)ptr;
	if (p < base || p >= base + size) {
		*avail = 0;
		return false;
	}
	*avail = (base + size) - p;
	return true;
}

uint32_t of_ci_reserve_guest_buffer(of_ci_context *ctx, uint32_t size,
	                                uint32_t align, uint32_t *previous_next)
{
	/* The OF `claim` arena is guest physical.  Keep reservation separate from
	 * publication: callers must not turn an unbacked host address into a guest
	 * pointer merely because the allocator found a numeric slot. */
	if (!ctx || size == 0 || align == 0 || (align & (align - 1)) != 0)
		return 0;
	uint64_t aligned = ((uint64_t)ctx->claim_next + align - 1) & ~(uint64_t)(align - 1);
	uint64_t end = aligned + size;
	if (aligned > UINT32_MAX || end > UINT32_MAX ||
	    (ctx->claim_limit && end > ctx->claim_limit))
		return 0;
	if (previous_next)
		*previous_next = ctx->claim_next;
	ctx->claim_next = (uint32_t)end;
	return (uint32_t)aligned;
}

bool of_ci_rollback_guest_buffer(of_ci_context *ctx, uint32_t previous_next,
	                             uint32_t base, uint32_t size)
{
	uint64_t end = (uint64_t)base + size;
	if (!ctx || base == 0 || size == 0 || end > UINT32_MAX ||
	    ctx->claim_next != (uint32_t)end)
		return false;
	ctx->claim_next = previous_next;
	return true;
}

bool of_ci_ihandle_is_node(of_ci_context *ctx, of_ihandle ih, const char *name)
{
	if (!ctx || !name || ih < 1 || ih > (unsigned)ctx->n_ihandles)
		return false;
	struct of_node *node = ctx->ihandles[ih - 1];
	return node && node->name && strcmp(node->name, name) == 0;
}

/* ---------------------------------------------------------------------- */
/* finddevice: component-wise, unit-address-insensitive matching (ADV-1)   */
/* ---------------------------------------------------------------------- */

/* length of the node-name portion (before '@'), 0 if it starts with '@' */
static size_t name_base_len(const char *s)
{
	const char *at = strchr(s, '@');
	return at ? (size_t)(at - s) : strlen(s);
}

static const char *unit_addr(const char *s)
{
	const char *at = strchr(s, '@');
	return at ? at + 1 : "";
}

/* does canonical node `node_name` match path component `comp`? */
static bool comp_match(const char *node_name, const char *comp, size_t comp_len)
{
	/* component may be "mac-io", "mac-io@c", or "@0" (unit-only). */
	size_t cbase = 0;
	{
		const char *at = (const char *)memchr(comp, '@', comp_len);
		cbase = at ? (size_t)(at - comp) : comp_len;
	}
	if (cbase == 0) {
		/* unit-address-only component: match by unit address */
		const char *cu = "";
		size_t culen = 0;
		const char *at = (const char *)memchr(comp, '@', comp_len);
		if (at) { cu = at + 1; culen = comp_len - (cbase + 1); }
		const char *nu = unit_addr(node_name);
		return strlen(nu) == culen && strncmp(nu, cu, culen) == 0;
	}
	size_t nbase = name_base_len(node_name);
	if (!(nbase == cbase && strncmp(node_name, comp, cbase) == 0))
		return false;
	/* ADV-1: the base name matches. If the QUERY carries a unit address, the
	 * node's unit address must also match (unit-address-INSENSITIVE applies
	 * ONLY when the query OMITS the address — handled by the cbase==0 / no-'@'
	 * paths). Without this, mac-io@99 would wrongly match node mac-io@c. */
	const char *cat = (const char *)memchr(comp, '@', comp_len);
	if (cat) {
		const char *cu = cat + 1;
		size_t culen = comp_len - (cbase + 1);
		const char *nu = unit_addr(node_name);
		return strlen(nu) == culen && strncmp(nu, cu, culen) == 0;
	}
	return true;
}

of_phandle of_dt_finddevice(of_ci_context *ctx, const char *path)
{
	if (!ctx || !path || path[0] != '/')
		return OF_INVALID_PHANDLE;
	struct of_node *node = ctx->root;
	const char *p = path + 1;
	while (*p) {
		const char *start = p;
		while (*p && *p != '/' && *p != ':') p++;
		size_t clen = (size_t)(p - start);
		if (clen == 0) { /* trailing or doubled '/' */
			if (*p == '/') p++;
			continue;
		}
		struct of_node *c = node->child, *found = NULL;
		for (; c; c = c->sibling) {
			if (comp_match(c->name, start, clen)) { found = c; break; }
		}
		if (!found)
			return OF_INVALID_PHANDLE;
		node = found;
		if (*p == ':') break;
		if (*p == '/') p++;
	}
	return node->phandle;
}

static struct of_node *node_by_phandle(struct of_node *n, of_phandle ph)
{
	if (!n) return NULL;
	if (n->phandle == ph) return n;
	for (struct of_node *c = n->child; c; c = c->sibling) {
		struct of_node *r = node_by_phandle(c, ph);
		if (r) return r;
	}
	return NULL;
}

/* Publish only the property spelling consumed by the exact Trampoline. The
 * v02.13 container's own BootScript creates AAPL,toolbox-image,lzss; later
 * admitted containers create AAPL,toolbox-parcels. Since HEAVY launches the ELF
 * directly, this is the measured BootScript action we must preserve. */
bool of_ci_set_toolbox_payload(of_ci_context *ctx, bool lzss_property,
                               uint32_t rom_virt, uint32_t size)
{
	if (!ctx) return false;
	of_phandle ph = of_dt_finddevice(ctx, "/rom/macos");
	struct of_node *macos = node_by_phandle(ctx->root, ph);
	if (!macos) return false;
	struct of_prop *toolbox = NULL;
	unsigned matches = 0;
	for (struct of_prop *p = macos->props; p; p = p->next) {
		if (strcmp(p->name, "AAPL,toolbox-parcels") == 0 ||
		    strcmp(p->name, "AAPL,toolbox-image,lzss") == 0) {
			toolbox = p;
			++matches;
		}
	}
	if (matches != 1 || toolbox->data != ctx->tb_parcels || toolbox->len != 8)
		return false;
	toolbox->name = lzss_property ? "AAPL,toolbox-image,lzss" :
	                                "AAPL,toolbox-parcels";
	ctx->tb_parcels[0] = (uint8_t)(rom_virt >> 24);
	ctx->tb_parcels[1] = (uint8_t)(rom_virt >> 16);
	ctx->tb_parcels[2] = (uint8_t)(rom_virt >> 8);
	ctx->tb_parcels[3] = (uint8_t)(rom_virt);
	ctx->tb_parcels[4] = (uint8_t)(size >> 24);
	ctx->tb_parcels[5] = (uint8_t)(size >> 16);
	ctx->tb_parcels[6] = (uint8_t)(size >> 8);
	ctx->tb_parcels[7] = (uint8_t)(size);
	return true;
}

/* NS_M18_OFCI_PATHS gate (PR #211 / #212, on the #201 critical path) — enables the
 * real path-stringifying implementations of package-to-path / instance-to-path /
 * canon (below). Default-OFF for the RED->GREEN A/B ladder in
 * docs/planning/newsheep/2026-07-10-parcel-attach-fix-task0.md; flip default-ON once
 * the ladder proves it grows the SysZone / clears #201. NewWorld-trampoline path only
 * (the whole OF-CI is of_ci_create_core99, so no OldWorld exposure). */
static bool ofci_paths_on(void)
{
	static int v = -1;
	if (__builtin_expect(v < 0, false)) {
		v = MachineOfciPathsEnabled() ? 1 : 0;
	}
	return v != 0;
}

/* Build node n's absolute IEEE-1275 device path (e.g. "/pci@f2000000/mac-io@c")
 * into buf; returns the path length (excluding the NUL), or -1 on a bad node or if
 * the path would overflow buflen. This is the write the stubbed path primitives were
 * missing: the target nodes already exist in our tree (R0 recon MEASURED phandle 0x17
 * = /display, ih=4 -> /pci/mac-io/nvram present), only the stringification was absent,
 * so the Trampoline's following finddevice/open on the OUTPUT BUFFER failed and its
 * device-tree copy / parcel-attach pass attached nothing (empty root-closure spec ->
 * #201). Bottom-up parent-chain walk; mirrors of_dt_dump_node's top-down canonical
 * join. The root node (empty name) contributes only the leading '/'. */
static int of_dt_node_abspath(struct of_node *n, char *buf, int buflen)
{
	if (!n || !buf || buflen <= 0) return -1;
	const struct of_node *chain[32];
	int depth = 0;
	for (const struct of_node *p = n; p; p = p->parent) {
		if (depth >= (int)(sizeof(chain) / sizeof(chain[0]))) return -1;  /* pathological */
		chain[depth++] = p;
	}
	/* Compute total length in size_t before writing so an overflowing buflen
	 * never causes signed overflow or leaves partial bytes in caller RAM. */
	size_t total = 0;
	for (int i = depth - 1; i >= 0; i--) {
		const char *nm = chain[i]->name;
		if (!nm || nm[0] == '\0') continue;
		size_t nl = strlen(nm);
		if (nl > (size_t)INT32_MAX - 1u || total > (size_t)INT32_MAX - 1u - nl)
			return -1;
		total += 1u + nl;
	}
	if (total == 0) total = 1u;                     /* root itself -> "/" */
	if (total + 1u > (size_t)buflen) return -1;

	size_t pos = 0;
	for (int i = depth - 1; i >= 0; i--) {          /* root .. n */
		const char *nm = chain[i]->name;
		if (!nm || nm[0] == '\0') continue;         /* root: no name segment */
		buf[pos++] = '/';
		size_t nl = strlen(nm);
		memcpy(buf + pos, nm, nl);
		pos += nl;
	}
	if (pos == 0) buf[pos++] = '/';                 /* n was the root itself -> "/" */
	buf[pos] = '\0';
	return (int)pos;
}

static struct of_prop *prop_find(struct of_node *n, const char *name)
{
	if (!n || !name) return NULL;
	for (struct of_prop *p = n->props; p; p = p->next)
		if (strcmp(p->name, name) == 0) return p;
	return NULL;
}

/* ---------------------------------------------------------------------- */
/* NS_OFCI_DT_DUMP — structured device-tree emitter (OF-diff harness)     */
/* ---------------------------------------------------------------------- */
/* WHY: the OF-diff harness (docs/archive/2026-07/planning/newsheep/2026-07-09-of-diff-harness-spec.md,
 * PR #211, issue #194) turns OF-CI FAITHFULNESS into a repeatable, gated report. The
 * COMPLETENESS half is measured from the ROM's own demand (NS_OFCI_TRACE getprop/finddevice
 * NOT-FOUND lines). This emitter is the FAITHFULNESS half's SUPPLY side: it walks OUR live
 * Core99 DT and prints every (node-path, prop, value) so tools/of-diff.py can diff our
 * served values against the QEMU/OpenBIOS reference corpus + the IEEE-1275/Apple bindings.
 *
 * HOW: recursive pre-order walk building canonical '/'-joined paths (root printed as "/").
 * Each property is dumped as a big-endian hex byte string (matches how getprop returns the
 * blob to the guest, and how the QEMU-side corpus records `value_hex`). Non-perturbing:
 * read-only over the tree, gated (default-OFF), NewWorld-trampoline path only.
 *
 * OUTPUT (one line per property, greppable prefix [OFCI-DT]):
 *   [OFCI-DT] node=/cpus/PowerPC,G4@0 ph=7 prop=timebase-frequency len=4 val=0d5f7480
 * plus one node header line so empty-property nodes still appear:
 *   [OFCI-DT] node=/cpus/PowerPC,G4@0 ph=7 nprops=13
 */
static void of_dt_dump_node(FILE *fp, struct of_node *n, const char *parent_path)
{
	/* Build this node's absolute path. Root (empty name) is "/"; children join
	 * with '/' but avoid a doubled leading slash under root. */
	char path[512];
	if (!n->name || n->name[0] == '\0') {
		snprintf(path, sizeof(path), "/");
	} else if (parent_path && strcmp(parent_path, "/") == 0) {
		snprintf(path, sizeof(path), "/%s", n->name);
	} else {
		snprintf(path, sizeof(path), "%s/%s", parent_path ? parent_path : "", n->name);
	}

	int nprops = 0;
	for (struct of_prop *p = n->props; p; p = p->next) nprops++;
	fprintf(fp, "[OFCI-DT] node=%s ph=%u nprops=%d\n", path, (unsigned)n->phandle, nprops);

	for (struct of_prop *p = n->props; p; p = p->next) {
		fprintf(fp, "[OFCI-DT] node=%s ph=%u prop=%s len=%d val=",
		        path, (unsigned)n->phandle, p->name, p->len);
		if (p->len > 0 && p->data) {
			const unsigned char *b = (const unsigned char *)p->data;
			for (int i = 0; i < p->len; i++) fprintf(fp, "%02x", b[i]);
		}
		fprintf(fp, "\n");
	}

	for (struct of_node *c = n->child; c; c = c->sibling)
		of_dt_dump_node(fp, c, path);
}

void of_ci_dump_devicetree(of_ci_context *ctx, FILE *fp)
{
	if (!ctx || !ctx->root || !fp) return;
	fprintf(fp, "[OFCI-DT] BEGIN device-tree dump (OF-diff harness, faithfulness supply side)\n");
	of_dt_dump_node(fp, ctx->root, NULL);
	fprintf(fp, "[OFCI-DT] END device-tree dump\n");
}

int of_dt_getproplen(of_ci_context *ctx, of_phandle ph, const char *name)
{
	if (!ctx || !name) return -1;
	struct of_node *n = node_by_phandle(ctx->root, ph);
	if (!n) return -1;
	struct of_prop *p = prop_find(n, name);
	return p ? p->len : -1;
}

bool of_dt_prop_is_nonfinal(of_ci_context *ctx, of_phandle ph, const char *name)
{
	if (!ctx || !name) return false;
	struct of_node *n = node_by_phandle(ctx->root, ph);
	if (!n) return false;
	struct of_prop *p = prop_find(n, name);
	return p && p->nonfinal;
}

/* ---------------------------------------------------------------------- */
/* call-method backend table + ihandle table                              */
/* ---------------------------------------------------------------------- */

bool of_ci_register_method(of_ci_context *ctx, const char *method,
                           of_call_method_fn fn, void *opaque)
{
	if (ctx->n_methods >= OF_MAX_METHODS) return false;
	ctx->methods[ctx->n_methods].name = method;
	ctx->methods[ctx->n_methods].fn = fn;
	ctx->methods[ctx->n_methods].opaque = opaque;
	ctx->n_methods++;
	return true;
}

static of_ihandle ihandle_open(of_ci_context *ctx, struct of_node *n)
{
	/* Consume unused slots below OF_MAX_IHANDLES first so freshly closed
	 * handles are not recycled immediately and n_ihandles remains a monotonic
	 * high-water mark (preserving ihandle_node()'s upper-bound contract).
	 * Once the table has reached capacity, scan round-robin for a slot
	 * tombstoned by legacy `close` so >64 open/close cycles do not exhaust
	 * the table permanently (#2932). All-64-live still refuses with 0. */
	if (ctx->n_ihandles < OF_MAX_IHANDLES) {
		int idx = ctx->n_ihandles++;
		ctx->ihandles[idx] = n;
		ctx->ih_pos[idx] = 0;
		return (of_ihandle)(idx + 1); /* 1-based */
	}
	int start = ctx->ihandle_reuse_cursor;
	if (start < 0 || start >= OF_MAX_IHANDLES) start = 0;
	for (int k = 0; k < OF_MAX_IHANDLES; k++) {
		int idx = (start + k) % OF_MAX_IHANDLES;
		if (ctx->ihandles[idx] == NULL) {
			ctx->ihandles[idx] = n;
			ctx->ih_pos[idx] = 0;
			ctx->ihandle_reuse_cursor = (idx + 1) % OF_MAX_IHANDLES;
			return (of_ihandle)(idx + 1); /* 1-based */
		}
	}
	return OF_INVALID_IHANDLE;
}

/* Resolve a guest-supplied instance-handle cell to its node, or NULL.
 *
 * Technical: compare the whole unsigned of_cell against the table size before
 * indexing. The shim zero-extends 32-bit guest cells, so 0x80000000..0xffffffff
 * are reachable; a signed `(int)ih <= n_ihandles` turned them negative and let
 * them pass, and a narrowing to of_ihandle first would let a 64-bit host cell
 * such as 0x1_00000004 alias handle 4. Callers that go on to index ih_pos[]
 * may do so with (cell - 1) only after this returns non-NULL.
 * Plain terms: a bad handle from the guest names no instance; it must not
 * read or write memory past the 64-entry instance table.
 * This does not say the instance is open or of any particular type: a closed
 * (tombstoned) slot returns NULL, and callers still check the node kind. */
static struct of_node *ihandle_node(const of_ci_context *ctx, of_cell ih)
{
	return ih >= 1 && ih <= (of_cell)(unsigned)ctx->n_ihandles
	           ? ctx->ihandles[ih - 1] : NULL;
}

/* Narrow an instance-handle cell to of_ihandle for an API that takes the
 * 32-bit type (the legacy-NVRAM admission check, call-method backends).
 *
 * Technical: of_cell is 64-bit on the host, so a plain (of_ihandle) cast maps
 * 0x1_00000004 to handle 4; a cell that does not fit becomes the invalid
 * handle 0 instead. Every value <= 0xffffffff, which includes every handle the
 * guest shim can produce, narrows unchanged.
 * Plain terms: an over-wide cell must not impersonate a real open instance.
 * This is not a bounds check against the table; the callee still does that. */
static of_ihandle ihandle_from_cell(of_cell ih)
{
	return ih <= UINT32_MAX ? (of_ihandle)ih : OF_INVALID_IHANDLE;
}

#ifdef NS_OFCI_TEST_HOOKS
/* Test-only, compiled solely into test_openfirmware_ci (see its Makefile rule).
 * Puts `ph`'s node in the first slot past n_ihandles, the slot handle
 * n_ihandles+1 would index. Production never reaches this state today (slots
 * are calloc'd and only appended), so without it a widened bound such as
 * `ih <= OF_MAX_IHANDLES` is indistinguishable from the correct one. The
 * state is what a future close/reuse scheme that shrinks n_ihandles would
 * leave behind, which is exactly when that widened bound would resurrect a
 * closed instance; the hook lets the test pin the bound before then. */
bool of_ci_test_stale_ihandle_slot(of_ci_context *ctx, of_phandle ph)
{
	if (!ctx || ctx->n_ihandles >= OF_MAX_IHANDLES) return false;
	struct of_node *n = node_by_phandle(ctx->root, ph);
	if (!n) return false;
	ctx->ihandles[ctx->n_ihandles] = n;
	return true;
}

/* Test-only OOM injection for setprop (#2932): 1 = fail data malloc,
 * 2 = fail name strdup, 3 = fail of_prop calloc. One-shot (resets to 0). */
static int s_test_fail_setprop_alloc = 0;
void of_ci_test_fail_next_setprop_alloc(int fail_kind)
{
	s_test_fail_setprop_alloc = fail_kind;
}
#endif

/* ---------------------------------------------------------------------- */
/* the OF-CI dispatcher                                                    */
/* ---------------------------------------------------------------------- */

/* The 21 statically-enumerated direct services (FINDINGS-s2a-ofci-dt.md). */
static const char *const DIRECT_SERVICES[] = {
	"getprop", "getproplen", "finddevice", "close", "setprop", "open",
	"seek", "parent", "exit", "read", "package-to-path",
	"instance-to-package", "write", "instance-to-path", "peer", "test",
	"canon", "quiesce", "nextprop", "child", "claim",
};
static const int N_DIRECT_SERVICES =
	(int)(sizeof(DIRECT_SERVICES) / sizeof(DIRECT_SERVICES[0]));

static bool is_direct_service(const char *name)
{
	for (int i = 0; i < N_DIRECT_SERVICES; i++)
		if (strcmp(name, DIRECT_SERVICES[i]) == 0) return true;
	return false;
}

/* S2b OWING (adversary Finding 5, pre-wiring): this cell model is host-native —
 * of_cell is a 64-bit host value and cell_str/cell_ptr reinterpret a cell as a
 * raw HOST pointer (the unit test passes host const char* / buffers). The real
 * MacOS.elf producer writes 32-bit BIG-ENDIAN cells at [r2-0xc] carrying
 * GUEST-PHYSICAL string/buffer pointers. Before S2b wires the real producer,
 * a 32-bit-BE-cell decode + guest->host pointer translation shim MUST replace
 * these two casts (and the of_cell width / array packing in of_ci_callback). */
static inline const char *cell_str(of_cell c) { return (const char *)(uintptr_t)c; }
static inline void *cell_ptr(of_cell c)       { return (void *)(uintptr_t)c; }

/* nextprop: write the name AFTER `prev` (NULL/"" -> first) into `buf`.
 * returns 1 (next exists), 0 (no more / `prev` was the last), -1 (bad node,
 * `prev` is a non-empty name that is not a property of the node — IEEE-1275
 * "invalid previous", OR `buf` lacks remaining space before configured guest
 * RAM end). */
static int do_nextprop(of_ci_context *ctx, of_phandle ph,
                       const char *prev, char *buf)
{
	struct of_node *n = node_by_phandle(ctx->root, ph);
	if (!n) return -1;
	size_t avail = SIZE_MAX;
	if (buf && !guest_ram_avail(ctx, buf, &avail)) return -1;
	struct of_prop *p = n->props;
	if (prev && prev[0]) {
		bool matched = false;
		for (; p; p = p->next)
			if (strcmp(p->name, prev) == 0) { p = p->next; matched = true; break; }
		if (!matched) {
			if (buf) {
				if (avail < 1u) return -1;
				buf[0] = '\0';
			}
			return -1; /* unknown previous */
		}
	}
	if (!p) {
		if (buf) {
			if (avail < 1u) return -1;
			buf[0] = '\0';
		}
		return 0;
	}
	if (buf) {
		size_t need = strlen(p->name) + 1u;
		if (need > avail) return -1;
		memcpy(buf, p->name, need);
	}
	return 1;
}


/* Bounded strict services use an explicit transaction: no guest pointer aliases
 * enter here, and no cursor/handle/property publishes before result delivery.
 * The legacy dispatcher remains separate so admission cannot widen by accident. */
static of_node *nvram_instance(of_ci_context *ctx, of_cell ih) {
    return ihandle_node(ctx, ih);
}
static void nvram_free_property(of_prop *p) {
    if (!p) return;
    if (p->owned) free((void *)p->data);
    if (p->owned_name) free((void *)p->name);
    free(p);
}
int of_ci_nvram_service_shape(const char *service, unsigned *in, unsigned *out) {
    struct Entry { const char *name; unsigned in, out; };
    static const Entry entries[] = {
        {"finddevice",1,1},{"getproplen",2,1},{"getprop",4,1},
        {"setprop",4,1},{"nextprop",3,1},{"open",1,1},{"close",1,0},
        {"instance-to-package",1,1},{"package-to-path",3,1},
        {"instance-to-path",3,1},{"canon",3,1},{"peer",1,1},
        {"child",1,1},{"parent",1,1},{"seek",3,1},{"read",3,1},
        {"write",3,1},{"call-method",2,2},{"test",1,1},
        {"claim",3,1},{"release",2,0},{"quiesce",0,0},{"exit",0,0}
    };
    for (const auto &e : entries) if (!strcmp(service,e.name)) {
        *in=e.in; *out=e.out; return 0;
    }
    return -1;
}
/* This allowlist is an attachment policy, not a generic legacy dispatcher.
 * Reject before pointer decoding, and recheck at the stage that consumes
 * host-owned inputs. This prevents an alternate entrypoint from widening it. */
bool of_ci_nvram_attachment_shape(const of_ci_context *ctx,const char *svc,unsigned ni,unsigned nr) {
    if(!of_ci_has_nvram_attachment(ctx) || !svc) return false;
    static const char *allowed[]={"finddevice","getproplen","getprop","nextprop",
        "open","close","instance-to-package","package-to-path","instance-to-path",
        "canon","peer","child","parent","seek","read","write","call-method","exit","quiesce"};
    for(const char *name:allowed) if(!strcmp(name,svc)) {
        unsigned wi=0,wo=0;
        return !of_ci_nvram_service_shape(svc,&wi,&wo) && ni==wi && nr==wo;
    }
    return false;
}
static bool attachment_target(of_ci_context *ctx,const char *svc,const of_cell *in) {
    auto &s=*ctx->nvram;
    // Guest handles have context-local integer identity, not external provenance.
    // A stale/nonexistent/foreign-package stream never reaches a backend.
    if(!strcmp(svc,"open"))
        return node_by_phandle(ctx->root,of_dt_finddevice(ctx,(const char *)(uintptr_t)in[0]))==s.node;
    if(!strcmp(svc,"close")||!strcmp(svc,"seek")||!strcmp(svc,"read")||!strcmp(svc,"write"))
        return nvram_instance(ctx,in[0])==s.node;
    if(!strcmp(svc,"call-method"))
        return nvram_instance(ctx,in[1])==s.node && !strcmp((const char *)(uintptr_t)in[0],"size");
    return true; // Explicit read-only tree queries or scoped EXIT/quiesce.
}
static bool strict_authority_valid(const of_ci_effect_authority *a) {
    return !a || (a->owner && a->available && a->prepare && a->finish);
}
bool of_ci_nvram_bind_effects(of_ci_context *ctx,const of_ci_effect_authority *a,
                             const of_ci_effect_authority *l) {
    if(!ctx||!ctx->nvram||ctx->nvram->started||ctx->nvram->bound||
       !strict_authority_valid(a)||!strict_authority_valid(l)) return false;
    if(a) ctx->nvram->allocator=*a;
    if(l) ctx->nvram->lifecycle=*l;
    ctx->nvram->bound=true;return true;
}
bool of_ci_nvram_exit_pending(const of_ci_context *c) {return c&&c->nvram&&c->nvram->exit_pending;}
bool of_ci_nvram_consume_exit(of_ci_context *c) {
    if(!of_ci_nvram_exit_pending(c)||c->nvram->marshalling) return false;
    c->nvram->exit_pending=false;return true;
}
unsigned of_ci_nvram_result_cells(const of_ci_context *c) {return c->nvram->result_cells;}
int of_ci_nvram_callback_result(const of_ci_context *c) {return c->nvram->callback_result;}
static of_ci_effect_kind strict_effect_kind(const char *s) {
    if(!strcmp(s,"claim")) return OF_EFFECT_CLAIM;
    if(!strcmp(s,"release")) return OF_EFFECT_RELEASE;
    if(!strcmp(s,"quiesce")) return OF_EFFECT_QUIESCE;
    return OF_EFFECT_EXIT;
}
static bool strict_effect_service(const char *s) {
    return !strcmp(s,"claim")||!strcmp(s,"release")||!strcmp(s,"quiesce")||!strcmp(s,"exit");
}
static bool strict_service_available(of_ci_context *ctx,const char *name) {
    unsigned ni,nr;
    if(of_ci_nvram_service_shape(name,&ni,&nr)) return false;
    if(!strict_effect_service(name)) return true;
    auto k=strict_effect_kind(name);
    auto &a=k<=OF_EFFECT_RELEASE?ctx->nvram->allocator:ctx->nvram->lifecycle;
    return a.available&&a.available(a.owner,k);
}
bool of_ci_nvram_begin_call(of_ci_context *ctx) {
    if (!of_ci_nvram_can_seal(ctx)) return false;
    if(ctx->nvram->terminal) return false;
    ctx->nvram->started=true;ctx->nvram->marshalling=true; return true;
}
void of_ci_nvram_end_call(of_ci_context *ctx, bool delivered) {
    if (!ctx || !ctx->nvram || !ctx->nvram->marshalling) return;
    if (ctx->nvram->active) of_ci_nvram_deliver(ctx,false);
    if (!delivered) ctx->nvram->faulted=true;
    ctx->nvram->marshalling=false;
}
int of_ci_nvram_stage(of_ci_context *ctx, of_cell *a, size_t *output_bytes) {
    if (!ctx || !ctx->nvram || !a || !output_bytes) return -1;
    of_nvram_state &s=*ctx->nvram;
    if (s.active || s.faulted || !s.marshalling) return -1;
    const char *svc=(const char *)(uintptr_t)a[0];
    unsigned ni=(unsigned)a[1],nr=(unsigned)a[2],want_in=0,want_out=0;
    if(!svc || a[1]>OF_CI_MAX_CELLS || a[2]>OF_CI_MAX_CELLS || 3+ni+nr>OF_CI_MAX_CELLS) return -1;
    bool known=of_ci_nvram_service_shape(svc,&want_in,&want_out)==0;
    bool method=!strcmp(svc,"call-method");
    // The opt-in legacy boundary cannot delegate tree/lifetime/allocator work
    // to this transaction engine, even if called without its normal marshaller.
    if (s.legacy && (!known || !(method || !strcmp(svc,"seek") ||
        !strcmp(svc,"read") || !strcmp(svc,"write")) ||
        !of_ci_legacy_nvram_instance(ctx, ihandle_from_cell(a[method ? 4 : 3])))) return -1;
    if(method ? (ni<2||nr<1) : (known&&(ni!=want_in||nr!=want_out))) return -1;
    if(s.attachment && (!of_ci_nvram_attachment_shape(ctx,svc,ni,nr) ||
       !attachment_target(ctx,svc,a+3))) return -1;
    s.active=true; s.executed=false; s.action=0; s.ticket=NULL; s.receipt=NULL;
    s.effect=NULL;s.effect_ticket=0;s.result_cells=nr;s.callback_result=OF_CI_OK;
    s.replacement=NULL; *output_bytes=0;
    of_cell *in=a+3,*out=in+ni;
    if(!known) {s.result_cells=0;s.callback_result=OF_CI_FAIL;return 0;}
    for (unsigned i=0;i<nr;++i) out[i]=(of_cell)-1;
    if (s.legacy && (method || !strcmp(svc,"seek"))) {
        uint8_t logical[8192];
        if (s.backend.snapshot(s.backend.owner, logical)) { of_ci_nvram_deliver(ctx,false); return -1; }
    }
    auto str=[](of_cell c) { return (const char *)(uintptr_t)c; };
    auto buf=[](of_cell c) { return (uint8_t *)(uintptr_t)c; };
    of_node *node=NULL;
    if(!strcmp(svc,"test")) out[0]=strict_service_available(ctx,str(in[0]))?0:(of_cell)-1;
    else if(strict_effect_service(svc)) {
        const auto kind=strict_effect_kind(svc);
        if(s.attachment && kind==OF_EFFECT_QUIESCE && s.quiesced) goto refuse;
        auto &authority=kind<=OF_EFFECT_RELEASE?s.allocator:s.lifecycle;
        if(!authority.available||!authority.available(authority.owner,kind)) {
            s.callback_result=OF_CI_FAIL;s.result_cells=0;return 0;
        }
        uint32_t result=UINT32_MAX;uint64_t ticket=0;
        uint32_t alignment=ni>2?in[2]:0;
        // Direct composite-CI placement policy, like this file's legacy claim
        // and OpenBIOS e5ac46dd libopenbios/ofmem_common.c:635. A byte-aligned
        // source buffer makes the v02.28 client's rounded-source-minus-buffer
        // relocation produce an unaligned free-bank base. Overalign only this
        // service's nonfixed claim; preserve size, fixed/release keys and the
        // generic allocator. This is not a universal IEEE page floor or full
        // OpenBIOS mapping/ownership equivalence (docs/newworld-boot/NVRAM-STRICT-OF.md).
        if(kind==OF_EFFECT_CLAIM && alignment)
            alignment=std::max(alignment,UINT32_C(0x1000));
        if(authority.prepare(authority.owner,kind,ni?in[0]:0,ni>1?in[1]:0,alignment,&result,&ticket)) {
            if(kind!=OF_EFFECT_CLAIM) {s.callback_result=OF_CI_FAIL;s.result_cells=0;}
            return 0;
        }
        if(!ticket) goto refuse;
        s.effect=&authority;s.effect_ticket=ticket;
        if(kind==OF_EFFECT_CLAIM) out[0]=result;
        if(kind==OF_EFFECT_EXIT) s.action=5;
        else if(s.attachment && kind==OF_EFFECT_QUIESCE) s.action=6;
    }
    else if (!strcmp(svc,"finddevice")) {
        const of_phandle ph=of_dt_finddevice(ctx,str(in[0]));
        // CI uses -1 for a failed lookup; the tree's internal invalid handle
        // is zero. Keep the existing whole-strict constructor policy intact.
        out[0]=s.attachment && ph==OF_INVALID_PHANDLE ? (of_cell)-1 : ph;
    }
    else if (!strcmp(svc,"getproplen"))
        out[0]=of_dt_getproplen(ctx,(of_phandle)in[0],str(in[1]));
    else if (!strcmp(svc,"getprop")) {
        node=node_by_phandle(ctx->root,(of_phandle)in[0]);
        of_prop *p=node?prop_find(node,str(in[1])):NULL;
        if (in[3]>1024*1024) goto refuse;
        if (p && p->len>=0) {
            *output_bytes=std::min((size_t)p->len,(size_t)in[3]);
            if (*output_bytes) memcpy(buf(in[2]),p->data,*output_bytes);
            out[0]=p->len;
        }
    } else if (!strcmp(svc,"setprop")) {
        node=node_by_phandle(ctx->root,(of_phandle)in[0]);
        if (in[3]>1024*1024 || !str(in[1])) goto refuse;
        if (node) {
            of_prop *p=(of_prop *)calloc(1,sizeof(of_prop));
            if (!p) goto refuse;
            s.replacement=p;
            p->name=strdup(str(in[1])); p->owned_name=true;
            p->len=(int)in[3]; p->owned=true;
            p->data=in[3]?malloc((size_t)in[3]):NULL;
            if (!p->name || (in[3]&&!p->data)) goto refuse;
            if (in[3]) memcpy((void *)p->data,buf(in[2]),(size_t)in[3]);
            s.property_node=node; s.property=prop_find(node,p->name);
            s.action=4; out[0]=in[3];
        }
    } else if (!strcmp(svc,"nextprop")) {
        node=node_by_phandle(ctx->root,(of_phandle)in[0]);
        of_prop *p=node?node->props:NULL;
        if (!node) return 0;
        if (*str(in[1])) {
            for (;p && strcmp(p->name,str(in[1]));p=p->next) {}
            if (!p) return 0;
            p=p->next;
        }
        const char *name=p?p->name:"";
        size_t n=strnlen(name,1024);
        if (n==1024) goto refuse;
        memcpy(buf(in[2]),name,n+1); *output_bytes=n+1; out[0]=p?1:0;
    } else if (!strcmp(svc,"open")) {
        node=node_by_phandle(ctx->root,of_dt_finddevice(ctx,str(in[0])));
        out[0]=0;
        if (node && ctx->n_ihandles<OF_MAX_IHANDLES) {
            s.action=1; s.index=(unsigned)ctx->n_ihandles;
            s.opened=node; out[0]=s.index+1;
        }
    } else if (!strcmp(svc,"close")) {
        if (nvram_instance(ctx,in[0])) { s.action=2; s.index=(unsigned)in[0]-1; }
    } else if (!strcmp(svc,"instance-to-package")) {
        node=nvram_instance(ctx,in[0]); out[0]=node?node->phandle:0;
    } else if (!strcmp(svc,"peer") || !strcmp(svc,"child") || !strcmp(svc,"parent")) {
        node=node_by_phandle(ctx->root,(of_phandle)in[0]);
        if (!strcmp(svc,"peer")) node=in[0]==0?ctx->root:(node?node->sibling:NULL);
        else if (!strcmp(svc,"child")) node=node?node->child:NULL;
        else node=node?node->parent:NULL;
        out[0]=node?node->phandle:0;
    } else if (!strcmp(svc,"package-to-path") || !strcmp(svc,"instance-to-path") || !strcmp(svc,"canon")) {
        if (in[2]>1024*1024) goto refuse;
        node=!strcmp(svc,"canon")?node_by_phandle(ctx->root,of_dt_finddevice(ctx,str(in[0]))):
            (!strcmp(svc,"instance-to-path")?nvram_instance(ctx,in[0]):node_by_phandle(ctx->root,(of_phandle)in[0]));
        if (node && in[2]) {
            int n=of_dt_node_abspath(node,(char *)buf(in[1]),(int)in[2]);
            if (n>=0) { out[0]=n; *output_bytes=strnlen((char *)buf(in[1]),(size_t)in[2])+1;
                if (*output_bytes>in[2]) goto refuse; }
        }
    } else if (!strcmp(svc,"call-method")) {
        s.result_cells=1; // Unknown method results have no defined meaning.
        if(!strcmp(str(in[0]),"size")) {
            if(ni!=2||nr!=2) goto refuse;
            if(nvram_instance(ctx,in[1])==s.node) {out[0]=0;out[1]=8192;s.result_cells=2;}
        }
    } else {
        if (nvram_instance(ctx,in[0])!=s.node) return 0;
        unsigned index=(unsigned)in[0]-1;
        if (!strcmp(svc,"seek")) {
            if (in[1]!=0 || in[2]>8192) return 0;
            s.action=3;s.index=index;s.position=in[2];out[0]=0;
        } else {
            uint64_t pos=ctx->ih_pos[index];
            if (in[2]>8192 || pos>8192) return 0;
            if (!strcmp(svc,"read")) {
                uint8_t logical[8192];
                if (s.backend.snapshot(s.backend.owner,logical)) goto refuse;
                size_t n=std::min((size_t)in[2],(size_t)(8192-pos));
                if(n) memcpy(buf(in[1]),logical+pos,n);
                *output_bytes=n;out[0]=n;
                s.action=3;s.index=index;s.position=pos+n;
            } else {
                if (in[2]>8192-pos) return 0;
                if (s.backend.prepare(s.backend.owner,(uint32_t)pos,buf(in[1]),(size_t)in[2],&s.ticket)) goto refuse;
                s.action=3;s.index=index;s.position=pos+in[2];out[0]=in[2];
            }
        }
    }
    return 0;
refuse:
    of_ci_nvram_deliver(ctx,false);
    return -1;
}
static void nvram_persist_job(void *opaque) {
    of_nvram_state *s=(of_nvram_state *)opaque;
    try { s->receipt=s->backend.persist(s->backend.owner,s->ticket); }
    catch (...) {
        // Store allocation/I/O exceptions can follow rename. Never cross the
        // executor ABI or manufacture a recoverable receipt after publication.
        fprintf(stderr,"[OFCI-STRICT] fatal: persistence exception, unreported commit\n");
        abort();
    }
}
int of_ci_nvram_execute(of_ci_context *ctx) {
    if (!ctx || !ctx->nvram || !ctx->nvram->active || ctx->nvram->faulted) return -1;
    of_nvram_state &s=*ctx->nvram;
    if (s.executed) { s.faulted=true; return -1; }
    s.executed=true;
    if (!s.ticket) return 0;
    s.backend.execute(s.backend.executor,nvram_persist_job,&s);
    if (!s.receipt || s.backend.finish(s.backend.owner,s.receipt)) { s.faulted=true; return -1; }
    return 0;
}
bool of_ci_nvram_deliver(of_ci_context *ctx, bool delivered) {
    if (!ctx || !ctx->nvram || !ctx->nvram->active) return false;
    of_nvram_state &s=*ctx->nvram;
    delivered=delivered&&!s.faulted&&s.executed;
    if (s.ticket && s.backend.acknowledge(s.backend.owner,s.ticket,delivered)) delivered=false;
    if(s.effect) {
        s.effect->finish(s.effect->owner,s.effect_ticket,delivered);
        s.effect=NULL;s.effect_ticket=0;
    }
    if (delivered) {
        if(s.action==5) {s.exit_pending=true;s.terminal=true;}
        if(s.action==6) s.quiesced=true;
        if (s.action==1) { ctx->ihandles[s.index]=s.opened;ctx->ih_pos[s.index]=0;++ctx->n_ihandles; }
        else if (s.action==2) ctx->ihandles[s.index]=NULL; // permanent tombstone
        else if (s.action==3) ctx->ih_pos[s.index]=s.position;
        else if (s.action==4) {
            of_prop **at=&s.property_node->props;
            while (*at && *at!=s.property) at=&(*at)->next;
            s.replacement->next=*at?(*at)->next:NULL;
            nvram_free_property(*at); *at=s.replacement;s.replacement=NULL;
        }
    } else s.faulted=true; // includes no-op writes: engine seal MUST query this context
    nvram_free_property(s.replacement);s.replacement=NULL;
    s.backend.dispose(s.backend.owner,s.ticket,s.receipt);
    s.ticket=NULL;s.receipt=NULL;s.active=false;
    return delivered;
}

static int of_ci_dispatch(of_ci_context *ctx, of_cell *array)
{
	if (!ctx || !array || (ctx->nvram && !ctx->nvram->legacy)) return OF_CI_FAIL;

	/* Validate n_args / n_rets as unsigned of_cell BEFORE narrowing to int or
	 * forming &array[3 + n_args] (#2932). Technical: a host caller passing
	 * 0xfffffff0 narrows to -16 as signed int and writes rets[0] below array on
	 * the stack; checking raw unsigned cells against OF_CI_MAX_CELLS prevents
	 * both negative-index underflow and 32/64-bit overflow. */
	of_cell raw_args = array[1];
	of_cell raw_rets = array[2];
	if (raw_args > OF_CI_MAX_CELLS || raw_rets > OF_CI_MAX_CELLS ||
	    3 + raw_args + raw_rets > OF_CI_MAX_CELLS) {
		ctx->unresolved++;
		return OF_CI_FAIL;
	}

	const char *service = cell_str(array[0]);
	if (of_ci_has_legacy_nvram(ctx) && service) {
		const bool method = !strcmp(service, "call-method");
		const bool storage = method || !strcmp(service, "read") ||
		    !strcmp(service, "write") || !strcmp(service, "seek");
		if (storage && raw_args >= (method ? 2u : 1u) &&
		    of_ci_legacy_nvram_instance(ctx, ihandle_from_cell(array[method ? 4 : 3])))
			return OF_CI_FAIL; // only the bounded marshaller may enter stage
	}
	int n_args = (int)raw_args;
	int n_rets = (int)raw_rets;
	of_cell *args = &array[3];
	of_cell *rets = &array[3 + n_args];

	if (!service) { ctx->unresolved++; return OF_CI_FAIL; }

	/* ---- call-method: resolve the method name against an injected double -- */
	if (strcmp(service, "call-method") == 0) {
		const char *method = (n_args >= 1) ? cell_str(args[0]) : NULL;
		of_ihandle ih = (n_args >= 2) ? ihandle_from_cell(args[1]) : OF_INVALID_IHANDLE;
		if (!method) { ctx->unresolved++; return OF_CI_FAIL; }
		for (int i = 0; i < ctx->n_methods; i++) {
			if (strcmp(ctx->methods[i].name, method) == 0) {
				int n_in = (n_args >= 2) ? n_args - 2 : 0;
				int n_out = n_rets;
				int catch_code = ctx->methods[i].fn(
					ctx->methods[i].opaque, method, ih,
					(n_in > 0) ? &args[2] : NULL, n_in,
					(n_out > 0) ? rets : NULL, n_out);
				if (n_rets >= 1) rets[0] = (of_cell)catch_code;
				return OF_CI_OK;
			}
		}
		/* method name not backed -> UNRESOLVED (anti-vacuity: a missing
		 * double FAILS the gate by construction). */
		/* #235 Track-2 / #212: log the unbacked method + its ihandle so a live
		 * boot can confirm WHICH instance is probed. The arbiter run surfaced a
		 * single `size` call-method with no backing double -- a genuine #212 gap.
		 * Logging the ihandle lets us confirm it is the disk-instance probe (the
		 * boot-disk ihandle) before deciding whether a faithful `size` backing is
		 * warranted. Diagnostic only (gated by NS_OFCI_TRACE) -- no behavior change:
		 * the return path is still OF_CI_FAIL exactly as before. (This branch runs
		 * above the function-scope s_ofci_trace cache initialized further down, so it
		 * reads the env directly -- the UNRESOLVED path is rare, so the cost is moot.) */
		{
#if NS_ENABLE_DIAGNOSTICS
			const char *te = getenv("NS_OFCI_TRACE");
			if (te && *te && strcmp(te, "0") != 0) {
				struct of_node *mn = (n_args >= 2) ? ihandle_node(ctx, args[1]) : NULL;
				fprintf(stderr, "[OFCI]   -> call-method('%s' ih=%u node=%s) UNRESOLVED "
				        "(no backing double)\n", method, (unsigned)ih,
				        (mn && mn->name) ? mn->name : "(none)");
			}
#endif
		}
		ctx->unresolved++;
		return OF_CI_FAIL;
	}

	/* ---- interpret: resolve the forth literal ---------------------------- */
	if (strcmp(service, "interpret") == 0) {
		const char *forth = (n_args >= 1) ? cell_str(args[0]) : NULL;
		if (forth && (strcmp(forth, "key?") == 0 ||
		              strcmp(forth, "key") == 0 ||
		              strcmp(forth, "reset-all") == 0)) {
			if (n_rets >= 1) rets[0] = 0; /* catch-result OK */
			return OF_CI_OK;
		}
		ctx->unresolved++;
		return OF_CI_FAIL;
	}

	/* ---- direct services ------------------------------------------------- */
	if (!is_direct_service(service)) {
		ctx->unresolved++;
		return OF_CI_FAIL;
	}

	/* NS_OFCI_TRACE=1 (dr68k recon 2026-06-16): log every direct OF-CI call with its
	 * key string args + (for getprop/getproplen) the result, so we can see WHICH DT
	 * property the guest's HandleSpecialNode (0x2073a8) reads-and-fails. Default-OFF. */
#if NS_ENABLE_DIAGNOSTICS
	static int s_ofci_trace = -1;
	if (__builtin_expect(s_ofci_trace < 0, false)) {
		const char *e = getenv("NS_OFCI_TRACE");
		/* "buf"/"2" -> buffered ring (VBL-safe); any other non-"0" -> per-call stderr
		 * (original). g_ofci_trace_mode mirrors s_ofci_trace so the emit helper knows
		 * the sink without re-getenv. */
		if (e && *e && strcmp(e, "0") != 0)
			s_ofci_trace = (strcmp(e, "buf") == 0 || strcmp(e, "2") == 0) ? 2 : 1;
		else
			s_ofci_trace = 0;
		g_ofci_trace_mode = s_ofci_trace;
	}
#else
	static const int s_ofci_trace = 0;
#endif
	if (__builtin_expect(s_ofci_trace > 0, false)) {
		/* arg0 is a PATH STRING only for finddevice; for getprop/getproplen/setprop/
		 * nextprop it is a PHANDLE (integer) and arg1 is the property name string. */
		bool a0_is_path = (strcmp(service,"finddevice")==0);
		bool has_prop = (strcmp(service,"getprop")==0 || strcmp(service,"getproplen")==0 ||
		                 strcmp(service,"setprop")==0 || strcmp(service,"nextprop")==0);
		if (a0_is_path) {
			const char *p0 = (n_args >= 1) ? cell_str(args[0]) : NULL;
			ofci_trace("%s path=%s", service, p0 ? p0 : "?");
		} else if (has_prop) {
			const char *p1 = (n_args >= 2) ? cell_str(args[1]) : NULL;
			ofci_trace("%s ph=%u prop=%s", service,
			        (n_args>=1)?(unsigned)args[0]:0, p1 ? p1 : "?");
		} else {
			ofci_trace("%s", service);
		}
	}

	if (strcmp(service, "finddevice") == 0) {
		const char *path = (n_args >= 1) ? cell_str(args[0]) : NULL;
		of_phandle ph = of_dt_finddevice(ctx, path);
		if (n_rets >= 1) rets[0] = (ph == OF_INVALID_PHANDLE) ? (of_cell)-1 : ph;
		if (s_ofci_trace > 0)
			ofci_trace("  -> finddevice(%s) = %s", path ? path : "(null)",
			        (ph==OF_INVALID_PHANDLE)?"NOT-FOUND(-1)":"ok");
	} else if (strcmp(service, "getprop") == 0) {
		of_phandle ph = (n_args >= 1) ? (of_phandle)args[0] : OF_INVALID_PHANDLE;
		const char *name = (n_args >= 2) ? cell_str(args[1]) : NULL;
		void *buf = (n_args >= 3) ? cell_ptr(args[2]) : NULL;
		of_cell raw_buflen = (n_args >= 4) ? args[3] : 0;
		struct of_node *n = name ? node_by_phandle(ctx->root, ph) : NULL;
		struct of_prop *p = (n && name) ? prop_find(n, name) : NULL;
		int len = -1;
		if (p) {
			if (buf && raw_buflen > 0) {
				size_t avail = 0;
				if (raw_buflen <= (of_cell)INT32_MAX &&
				    guest_ram_avail(ctx, buf, &avail) &&
				    (size_t)raw_buflen <= avail) {
					len = p->len;
					int buflen = (int)raw_buflen;
					int cp = (len < buflen) ? len : buflen;
					/* An empty property (setprop with no bytes) stores data=NULL,
					 * len=0. memcpy's source must be valid even for 0 bytes, so
					 * skip the call rather than hand libc a null pointer. */
					if (cp > 0 && p->data) memcpy(buf, p->data, (size_t)cp);
				}
			} else {
				len = p->len;
			}
		}
		if (n_rets >= 1) rets[0] = (of_cell)len;
		if (s_ofci_trace > 0)
			ofci_trace("  -> getprop(ph=%u,'%s') len=%d %s", (unsigned)ph,
			        name ? name : "(null)", len, (len < 0) ? "NOT-FOUND" : "");
	} else if (strcmp(service, "setprop") == 0) {
		/* Adversary fix #1: setprop MUST mutate the node (the Trampoline writes
		 * AAPL,toolbox-parcels / AAPL,reserved-memory-space|-io-space). The model
		 * stores const void* blobs, so store an OWNED malloc'd copy that lives for
		 * the DT's lifetime (freed in node_free). Returns the new length or -1 on
		 * invalid args, out-of-bounds length/buffer, or allocation failure (#2932). */
		of_phandle ph = (n_args >= 1) ? (of_phandle)args[0] : OF_INVALID_PHANDLE;
		const char *name = (n_args >= 2) ? cell_str(args[1]) : NULL;
		const void *src = (n_args >= 3) ? cell_ptr(args[2]) : NULL;
		of_cell raw_len = (n_args >= 4) ? args[3] : 0;
		struct of_node *n = (n_args >= 4 && name) ? node_by_phandle(ctx->root, ph) : NULL;
		int result = -1;
		if (n && name) {
			size_t name_len = strnlen(name, OF_CI_MAX_PROP_NAME + 1u);
			size_t avail = 0;
			bool args_ok = (name_len > 0 && name_len <= OF_CI_MAX_PROP_NAME &&
			                raw_len <= (of_cell)OF_CI_MAX_PROP_LEN);
			if (args_ok && raw_len > 0) {
				if (!src || !guest_ram_avail(ctx, src, &avail) ||
				    (size_t)raw_len > avail)
					args_ok = false;
			}
			if (args_ok) {
				int len = (int)raw_len;
				void *copy = NULL;
				bool alloc_ok = true;
#ifdef NS_OFCI_TEST_HOOKS
				int fail_kind = s_test_fail_setprop_alloc;
				s_test_fail_setprop_alloc = 0;
#else
				int fail_kind = 0;
#endif
				if (len > 0) {
					copy = (fail_kind == 1) ? NULL : malloc((size_t)len);
					if (!copy) {
						alloc_ok = false;
					} else {
						memcpy(copy, src, (size_t)len);
					}
				}
				if (alloc_ok) {
					struct of_prop *p = prop_find(n, name);
					if (p) {
						if (p->owned) free((void *)p->data);
						p->data = copy;
						p->len = len;
						p->owned = (copy != NULL);
						result = len;
					} else {
						char *namecopy = (fail_kind == 2) ? NULL : strdup(name);
						if (!namecopy) {
							free(copy);
						} else {
							struct of_prop *np = (fail_kind == 3)
							    ? NULL : node_add_prop(n, namecopy, copy, len, false);
							if (!np) {
								free(namecopy);
								free(copy);
							} else {
								np->owned = (copy != NULL);
								np->owned_name = true;
								result = len;
							}
						}
					}
				}
			}
		}
		if (n_rets >= 1) rets[0] = (of_cell)result;
	} else if (strcmp(service, "getproplen") == 0) {
		of_phandle ph = (n_args >= 1) ? (of_phandle)args[0] : OF_INVALID_PHANDLE;
		const char *name = (n_args >= 2) ? cell_str(args[1]) : NULL;
		int len = name ? of_dt_getproplen(ctx, ph, name) : -1;
		/* #281/#212: trace the RESULT, not just the request. The Trampoline's
		 * machine-description feature walker probes several properties with
		 * getproplen (never getprop) -- /aliases 'keyboard', pci/mac-io 'ranges' --
		 * and sets a capability bit only when the probe is FOUND. Without a result
		 * line those misses were invisible in the demand log, which is what let the
		 * under-provisioned-tree root cause hide. Mirrors the getprop trace above. */
		if (s_ofci_trace > 0)
			ofci_trace("  -> getproplen(ph=%u,'%s') len=%d %s",
			        (unsigned)ph, name ? name : "(null)", len,
			        (len < 0) ? "NOT-FOUND" : "");
		if (n_rets >= 1) rets[0] = (of_cell)len;
	} else if (strcmp(service, "nextprop") == 0) {
		of_phandle ph = (n_args >= 1) ? (of_phandle)args[0] : OF_INVALID_PHANDLE;
		const char *prev = (n_args >= 2) ? cell_str(args[1]) : NULL;
		char *buf = (n_args >= 3) ? (char *)cell_ptr(args[2]) : NULL;
		int r = do_nextprop(ctx, ph, prev, buf);
		if (n_rets >= 1) rets[0] = (of_cell)r;
	} else if (strcmp(service, "peer") == 0) {
		of_phandle ph = (n_args >= 1) ? (of_phandle)args[0] : OF_INVALID_PHANDLE;
		struct of_node *n = node_by_phandle(ctx->root, ph);
		of_phandle r = OF_INVALID_PHANDLE;
		if (ph == OF_INVALID_PHANDLE)
			r = ctx->root->phandle;       /* peer(0) == root */
		else if (n && n->sibling)
			r = n->sibling->phandle;
		if (n_rets >= 1) rets[0] = r;
	} else if (strcmp(service, "child") == 0) {
		of_phandle ph = (n_args >= 1) ? (of_phandle)args[0] : OF_INVALID_PHANDLE;
		struct of_node *n = node_by_phandle(ctx->root, ph);
		of_phandle r = (n && n->child) ? n->child->phandle : OF_INVALID_PHANDLE;
		if (n_rets >= 1) rets[0] = r;
	} else if (strcmp(service, "parent") == 0) {
		of_phandle ph = (n_args >= 1) ? (of_phandle)args[0] : OF_INVALID_PHANDLE;
		struct of_node *n = node_by_phandle(ctx->root, ph);
		of_phandle r = (n && n->parent) ? n->parent->phandle : OF_INVALID_PHANDLE;
		if (n_rets >= 1) rets[0] = r;
	} else if (strcmp(service, "open") == 0) {
		const char *path = (n_args >= 1) ? cell_str(args[0]) : NULL;
		of_phandle ph = of_dt_finddevice(ctx, path);
		struct of_node *n = node_by_phandle(ctx->root, ph);
		of_ihandle ih = n ? ihandle_open(ctx, n) : OF_INVALID_IHANDLE;
		if (s_ofci_trace > 0)
			ofci_trace("  -> open('%s') -> ph=%d ih=%d", path ? path : "(null)", (int)ph, (int)ih);
		if (ih != OF_INVALID_IHANDLE && (int)ih <= OF_MAX_IHANDLES)
			ctx->ih_pos[ih - 1] = 0;             /* fresh instance cursor */
		if (disk_serve_on())
			fprintf(stderr, "[DISK-OPEN] open('%s') -> ihandle=%u node='%s'%s\n",
			        path ? path : "(null)",
			        (unsigned)ih, (n && n->name) ? n->name : "(none)",
			        node_is_bootdisk(n) ? " [BOOT-DISK: byte-serve armed]" : "");
		if (n_rets >= 1) rets[0] = ih;
	} else if (strcmp(service, "close") == 0) {
		/* IEEE-1275 close(ihandle -- ): tombstone the live instance slot so
		 * closed handles fail subsequent lookups and can be reclaimed by
		 * ihandle_open() once the 64-entry table fills (#2932). Invalid,
		 * over-wide, and already-closed handles are safe no-ops. */
		if (n_args >= 1 && ihandle_node(ctx, args[0]) != NULL) {
			of_ihandle ih = (of_ihandle)args[0];
			ctx->ihandles[ih - 1] = NULL;
			ctx->ih_pos[ih - 1] = 0;
		}
		if (n_rets >= 1) rets[0] = 0;
	} else if (strcmp(service, "instance-to-package") == 0) {
		struct of_node *n = (n_args >= 1) ? ihandle_node(ctx, args[0]) : NULL;
		of_phandle r = n ? n->phandle : OF_INVALID_PHANDLE;
		if (n_rets >= 1) rets[0] = r;
	} else if (strcmp(service, "package-to-path") == 0) {
		/* package-to-path(phandle, buf, buflen) -> write the node's full IEEE-1275
		 * device path into buf, return its length. The buffer arg is guest->host
		 * translated by the shim (SERVICE_DESC bit 1) and aliases guest memory, so
		 * writing it directly is the copy-back (same as getprop/nextprop). On the
		 * real boot this is called per-node during the Trampoline's device-tree copy
		 * pass (R0: phandle 0x17=/display via the pci peer-walk); the stub wrote
		 * nothing so the following open() read stale bytes and failed. */
		if (ofci_paths_on()) {
			of_phandle ph = (n_args >= 1) ? (of_phandle)args[0] : OF_INVALID_PHANDLE;
			char *buf = (n_args >= 2) ? (char *)cell_ptr(args[1]) : NULL;
			of_cell raw_buflen = (n_args >= 3) ? args[2] : 0;
			struct of_node *n = node_by_phandle(ctx->root, ph);
			size_t avail = 0;
			int len = -1;
			if (n && buf && raw_buflen > 0 && raw_buflen <= (of_cell)INT32_MAX &&
			    guest_ram_avail(ctx, buf, &avail) && (size_t)raw_buflen <= avail) {
				len = of_dt_node_abspath(n, buf, (int)raw_buflen);
			}
			if (n_rets >= 1) rets[0] = (of_cell)(len < 0 ? 0 : len);
			if (s_ofci_trace > 0)
				ofci_trace("  -> package-to-path(ph=%u) len=%d path=%s",
				        (unsigned)ph, len, (len > 0) ? buf : "(fail)");
		} else {
			if (n_rets >= 1) rets[0] = 0;                 /* R1-gate default: stub */
		}
	} else if (strcmp(service, "instance-to-path") == 0) {
		/* instance-to-path(ihandle, buf, buflen) -> ihandle -> package -> full path.
		 * R0: ih=4 = /chosen nvram ihandle -> /pci@f2000000/mac-io@c/nvram (present). */
		if (ofci_paths_on()) {
			of_ihandle ih = (n_args >= 1) ? ihandle_from_cell(args[0]) : OF_INVALID_IHANDLE;
			char *buf = (n_args >= 2) ? (char *)cell_ptr(args[1]) : NULL;
			of_cell raw_buflen = (n_args >= 3) ? args[2] : 0;
			struct of_node *n = (n_args >= 1) ? ihandle_node(ctx, args[0]) : NULL;
			size_t avail = 0;
			int len = -1;
			if (n && buf && raw_buflen > 0 && raw_buflen <= (of_cell)INT32_MAX &&
			    guest_ram_avail(ctx, buf, &avail) && (size_t)raw_buflen <= avail) {
				len = of_dt_node_abspath(n, buf, (int)raw_buflen);
			}
			if (n_rets >= 1) rets[0] = (of_cell)(len < 0 ? 0 : len);
			if (s_ofci_trace > 0)
				ofci_trace("  -> instance-to-path(ih=%u) len=%d path=%s",
				        (unsigned)ih, len, (len > 0) ? buf : "(fail)");
		} else {
			if (n_rets >= 1) rets[0] = 0;
		}
	} else if (strcmp(service, "canon") == 0) {
		/* canon(path, buf, buflen) -> canonicalize path into buf, return length.
		 * Resolve the node via finddevice (component matching normalizes unit
		 * addresses), then re-stringify its canonical path. R0 note: the single
		 * canon call on the boot path is boot-device resolution over an EMPTY
		 * /chosen bootpath (a present-node DATA gap, tracked separately), NOT the
		 * parcel-attach path — so this correct stringification will still return 0
		 * for the empty-bootpath input; it is here for OF completeness, not #201. */
		if (ofci_paths_on()) {
			const char *path = (n_args >= 1) ? cell_str(args[0]) : NULL;
			char *buf = (n_args >= 2) ? (char *)cell_ptr(args[1]) : NULL;
			of_cell raw_buflen = (n_args >= 3) ? args[2] : 0;
			of_phandle ph = (path && path[0]) ? of_dt_finddevice(ctx, path)
			                                  : OF_INVALID_PHANDLE;
			struct of_node *n = (ph != OF_INVALID_PHANDLE)
			                        ? node_by_phandle(ctx->root, ph) : NULL;
			size_t avail = 0;
			int len = -1;
			if (n && buf && raw_buflen > 0 && raw_buflen <= (of_cell)INT32_MAX &&
			    guest_ram_avail(ctx, buf, &avail) && (size_t)raw_buflen <= avail) {
				len = of_dt_node_abspath(n, buf, (int)raw_buflen);
			}
			if (n_rets >= 1) rets[0] = (of_cell)(len < 0 ? 0 : len);
			if (s_ofci_trace > 0)
				ofci_trace("  -> canon('%s') len=%d", path ? path : "(null)", len);
		} else {
			if (n_rets >= 1) rets[0] = 0;
		}
	} else if (strcmp(service, "claim") == 0) {
		/* IEEE-1275 claim(virt, size, align) -> allocated base.
		 *  - align == 0: allocate at the exact `virt` (caller-chosen address);
		 *    honor it verbatim (this is how the OF caller pins a fixed region).
		 *  - align != 0: ignore `virt`, hand out `size` bytes from the bump arena
		 *    aligned up to max(align, page). Page-round the advance so successive
		 *    claims never overlap.
		 * This replaces the S2a stub return of 0, which the Trampoline consumed as
		 * "allocated at address 0" and then relocated/jumped into the zero gap. */
		uint32_t virt  = (n_args >= 1) ? (uint32_t)args[0] : 0;
		uint32_t size  = (n_args >= 2) ? (uint32_t)args[1] : 0;
		uint32_t align = (n_args >= 3) ? (uint32_t)args[2] : 0;
		uint32_t result;
		if (align == 0) {
			/* Tripwire (Stop-rule #13): a fixed-address claim overlapping the
			 * reserved r5-shim page [TRAMP_SHIM_ENTRY,+0x1000) would silently hand
			 * the producer our launch-shim page. The /mmu call-method `claim` is
			 * guarded by range_hits_shim in the mmu_backend; the direct IEEE-1275
			 * `claim` is the realistic fixed-claim path and must be loud too. */
			uint32_t csize = size ? size : 1;
			uint32_t cend  = virt + csize;
			if (cend < virt) cend = 0xffffffffu;          /* wrap clamp */
			if (virt < (ctx->shim_entry + 0x1000u) && cend > ctx->shim_entry)
				fprintf(stderr, "[S2B-SHIM-COLLIDE] direct claim [0x%08x,0x%08x) "
				        "overlaps the reserved r5-shim page [0x%08x,0x%08x) - "
				        "STOP (Stop-rule #13)\n",
				        virt, cend, ctx->shim_entry, ctx->shim_entry + 0x1000u);
			result = virt;                       /* fixed-address claim */
		} else if (ofci_claim_topdown_on() && ctx->claim_limit) {
			/* #235: FAITHFUL top-down placement (OpenBIOS find_area reverse). Allocate
			 * downward from a modeled top-of-RAM ceiling so anywhere-claims land HIGH,
			 * just below the ROM copy, like real OF. We reserve the top 1 MB (the
			 * OpenBIOS OF_CODE ROM copy at top-of-RAM, oracle §3) as the ceiling, then
			 * grow downward, page-aligning the block base DOWN. Never cross below
			 * claim_base (the 16 MB low floor) -- fall back to the bump path if we would.
			 * Gate default-OFF (see ofci_claim_topdown_on). */
			const uint32_t OF_CODE_TOP_RESERVE = 0x100000u; /* 1 MB ROM copy at top */
			if (ctx->claim_top == 0)
				ctx->claim_top = (ctx->claim_limit > OF_CODE_TOP_RESERVE)
				                     ? (ctx->claim_limit - OF_CODE_TOP_RESERVE) : ctx->claim_limit;
			uint32_t a    = (align < 0x1000u) ? 0x1000u : align;
			uint32_t adv  = (size + 0xfffu) & ~0xfffu;
			if (ctx->claim_top >= adv && (ctx->claim_top - adv) >= ctx->claim_base) {
				uint32_t base = (ctx->claim_top - adv) & ~(a - 1);
				result = base;
				ctx->claim_top = base;            /* next claim grows further down */
			} else {
				/* exhausted top-down headroom -> bottom-up bump fallback */
				uint32_t base = (ctx->claim_next + (a - 1)) & ~(a - 1);
				result = base;
				ctx->claim_next = base + adv;
			}
		} else {
			uint32_t a = (align < 0x1000u) ? 0x1000u : align;
			uint32_t base = (ctx->claim_next + (a - 1)) & ~(a - 1);
			uint32_t adv  = (size + 0xfffu) & ~0xfffu;
			result = base;
			ctx->claim_next = base + adv;
		}
		if (n_rets >= 1) rets[0] = (of_cell)result;
		ofci_claim_epoch_add_claim(ofci_claim_epoch_next_claim_id(), result, size);
	} else if (strcmp(service, "seek") == 0 && disk_serve_on()) {
		/* IEEE-1275 seek(ihandle, pos.hi, pos.lo -- status). Set the instance
		 * byte cursor for the boot disk; benign 0 for anything else. */
		struct of_node *n = (n_args >= 3) ? ihandle_node(ctx, args[0]) : NULL;
		if (node_is_bootdisk(n)) {
			of_ihandle ih = (of_ihandle)args[0];
			uint64_t pos = ((uint64_t)(uint32_t)args[1] << 32) | (uint32_t)args[2];
			ctx->ih_pos[ih - 1] = pos;
			fprintf(stderr, "[DISK-SEEK] ihandle=%u -> off=0x%llx\n",
			        (unsigned)ih, (unsigned long long)pos);
			if (n_rets >= 1) rets[0] = 0;        /* success */
		} else {
			if (n_rets >= 1) rets[0] = 0;
		}
	} else if (strcmp(service, "read") == 0 && disk_serve_on()) {
		/* IEEE-1275 read(ihandle, addr, len -- actual). Arg order VERIFIED on the
		 * live HEAVY trace (2026-07-06): args=[ihandle, buf(host), len]. Serve real
		 * volume bytes for the boot disk at the instance cursor; refuse if [buf,
		 * buf + len) exceeds the configured guest RAM window (#2932). */
		struct of_node *n = (n_args >= 3) ? ihandle_node(ctx, args[0]) : NULL;
		void    *buf = (n_args >= 3) ? cell_ptr(args[1]) : NULL;
		of_cell  raw_len = (n_args >= 3) ? args[2] : 0;
		if (node_is_bootdisk(n) && raw_len > 0) {
			size_t avail = 0;
			if (!buf || raw_len > UINT32_MAX ||
			    !guest_ram_avail(ctx, buf, &avail) ||
			    (size_t)raw_len > avail) {
				if (n_rets >= 1) rets[0] = (of_cell)-1;
			} else {
				of_ihandle ih = (of_ihandle)args[0];
				uint32_t len = (uint32_t)raw_len;
				uint64_t off = ctx->ih_pos[ih - 1];
				uint32_t got = disk_serve_bytes(off, len, buf);
				ctx->ih_pos[ih - 1] = off + got;
				const unsigned char *b = (const unsigned char *)buf;
				fprintf(stderr, "[DISK-SERVE] read ihandle=%u off=0x%llx len=0x%x -> "
				        "0x%x bytes sig=%02x%02x%02x%02x buf=%p vol='%s'\n",
				        (unsigned)ih, (unsigned long long)off, len, got,
				        got > 0 ? b[0] : 0, got > 1 ? b[1] : 0,
				        got > 2 ? b[2] : 0, got > 3 ? b[3] : 0, buf, disk_iso_path());
				if (n_rets >= 1) rets[0] = (of_cell)got;
			}
		} else {
			if (n_rets >= 1) rets[0] = 0;
		}
	} else {
		/* exit, write, test, quiesce (and read/seek when the serve gate is
		 * OFF): benign accepted handlers (seam exists; real semantics out of scope).
		 * They RESOLVE, so the gate stays satisfied. */
		if (n_rets >= 1) rets[0] = 0;
	}
	return OF_CI_OK;
}

/* Public entry: dispatch + an env-gated per-call trace (NS_M18_OFCI_TRACE).
 * The trace prints the resolved service, its raw input cells, and the first
 * return cell — the diagnostic ladder for the early CHRP boot-setup sequence
 * (finddevice/getprop/claim) before the /mmu phase. Default OFF = silent. */
int of_ci_callback(of_ci_context *ctx, of_cell *array)
{
#if NS_ENABLE_DIAGNOSTICS
	static int trace = -1;
	if (trace < 0) {
		const char *e = getenv("NS_M18_OFCI_TRACE");
		trace = (e && *e && strcmp(e, "0") != 0) ? 1 : 0;
	}
	if (!trace || !ctx || !array)
		return of_ci_dispatch(ctx, array);
#else
	return of_ci_dispatch(ctx, array);
#endif

	char svc_copy[128];
	const char *service = NULL;
	if (const char *raw_svc = cell_str(array[0])) {
		size_t slen = strnlen(raw_svc, sizeof(svc_copy) - 1);
		memcpy(svc_copy, raw_svc, slen);
		svc_copy[slen] = '\0';
		service = svc_copy;
	}
	of_cell raw_args = array[1];
	of_cell raw_rets = array[2];
	if (raw_args > OF_CI_MAX_CELLS || raw_rets > OF_CI_MAX_CELLS ||
	    3 + raw_args + raw_rets > OF_CI_MAX_CELLS) {
		int rc = of_ci_dispatch(ctx, array);
		fprintf(stderr, "[OFCI-TRACE] service=%s invalid counts nargs=0x%llx nrets=0x%llx -> (rc=%d)\n",
		        service ? service : "(null)",
		        (unsigned long long)raw_args, (unsigned long long)raw_rets, rc);
		return rc;
	}
	int n_args = (int)raw_args;
	int n_rets = (int)raw_rets;
	of_cell *args = &array[3];
	of_cell *rets = &array[3 + n_args];

	/* Snapshot traced input string before dispatch so a guest output buffer
	 * overlapping the service/arg string cannot erase its NUL terminator. */
	char arg_copy[128];
	const char *traced_arg = NULL;
	const char *raw_arg = NULL;
	if (service && n_args >= 1 &&
	    (strcmp(service, "call-method") == 0 || strcmp(service, "finddevice") == 0 ||
	     strcmp(service, "open") == 0 || strcmp(service, "canon") == 0)) {
		raw_arg = cell_str(args[0]);
	} else if (service && n_args >= 2 &&
	           (strcmp(service, "getprop") == 0 || strcmp(service, "getproplen") == 0)) {
		raw_arg = cell_str(args[1]);
	}
	if (raw_arg) {
		size_t alen = strnlen(raw_arg, sizeof(arg_copy) - 1);
		memcpy(arg_copy, raw_arg, alen);
		arg_copy[alen] = '\0';
		traced_arg = arg_copy;
	}

	int rc = of_ci_dispatch(ctx, array);

	char abuf[160]; size_t off = 0; abuf[0] = '\0';
	for (int i = 0; i < n_args && i < 6; i++) {
		int w = snprintf(abuf + off, sizeof(abuf) - off,
		                 "%s0x%llx", i ? "," : "",
		                 (unsigned long long)args[i]);
		if (w < 0 || (size_t)w >= sizeof(abuf) - off) break;
		off += (size_t)w;
	}
	const char *detail = "";
	char dbuf[256];
	if (service && strcmp(service, "call-method") == 0 && n_args >= 1) {
		snprintf(dbuf, sizeof(dbuf), " method=%s", traced_arg ? traced_arg : "?");
		detail = dbuf;
	} else if (service && strcmp(service, "instance-to-path") == 0 && n_args >= 1) {
        /* This input is a scalar ihandle (v02.28 uses /chosen nvram=4).
         * Treating it as a C string faults inside the observer before OF handoff.
         * Trace the handle without borrowing authority to read the output buffer. */
        snprintf(dbuf, sizeof(dbuf), " ih=%u", (unsigned)args[0]);
        detail = dbuf;
	} else if (service && (strcmp(service, "finddevice") == 0 ||
	                       strcmp(service, "open") == 0) && n_args >= 1) {
		/* #101 recon (2026-07-13): print the path arg so a finddevice -> -1
		 * (not-found) names WHICH device-tree path the ROM demanded but our
		 * tree lacks (the /aliases question). Read-only; args[0] = path str. */
		snprintf(dbuf, sizeof(dbuf), " path='%s'", traced_arg ? traced_arg : "?");
		detail = dbuf;
	} else if (service && strcmp(service, "canon") == 0 && n_args >= 2) {
		/* canon(in, outbuf, len): only format outbuf if dispatch wrote a NUL-terminated path. */
		const char *out = (rc == OF_CI_OK && n_rets >= 1 && (int64_t)rets[0] > 0) ? cell_str(args[1]) : NULL;
		snprintf(dbuf, sizeof(dbuf), " in='%s' out='%s'", traced_arg ? traced_arg : "?", out ? out : "(fail)");
		detail = dbuf;
	} else if (service && strcmp(service, "package-to-path") == 0 && n_args >= 2) {
		/* package-to-path(phandle, outbuf, len): only format outbuf if dispatch succeeded. */
		const char *out = (rc == OF_CI_OK && n_rets >= 1 && (int64_t)rets[0] > 0) ? cell_str(args[1]) : NULL;
		snprintf(dbuf, sizeof(dbuf), " phandle=0x%llx out='%s'",
		         (unsigned long long)args[0], out ? out : "(fail)");
		detail = dbuf;
	} else if (service && (strcmp(service, "getprop") == 0 ||
	                       strcmp(service, "getproplen") == 0) && n_args >= 2) {
		/* #101 recon: getprop(phandle, name, ...) — print the prop NAME so we
		 * can see WHICH /rom/macos properties the ROM actually reads (does it
		 * fetch AAPL,CodePrepare/CodeRegister, or only AAPL,toolbox-parcels?). */
		snprintf(dbuf, sizeof(dbuf), " ph=0x%llx prop='%s'",
		         (unsigned long long)args[0], traced_arg ? traced_arg : "?");
		detail = dbuf;
	}
	fprintf(stderr, "[OFCI-TRACE] service=%s%s nargs=%d args=[%s] -> ret=0x%llx (rc=%d)\n",
	        service ? service : "(null)", detail, n_args, abuf,
	        (unsigned long long)(n_rets >= 1 ? rets[0] : 0), rc);
	return rc;
}

unsigned of_ci_unresolved_count(const of_ci_context *ctx)
{
	return ctx ? ctx->unresolved : 0;
}
