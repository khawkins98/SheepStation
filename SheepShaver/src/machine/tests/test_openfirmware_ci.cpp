/*
 *  test_openfirmware_ci.cpp - unit tests for the OF-CI callback + Core99 DT
 *  (NS_M18 Stage 2a; standalone, no-boot, no kpx_cpu link — mirrors
 *  test_dev_openpic / test_paged_mmu: model + tests only, wiring deferred).
 *
 *  Oracle: the Q3 [QEMU-BEHAVIORAL] Trampoline trace as the expected-call
 *  sequence (dispatch-idiom ONLY, NEVER an address oracle). Spec:
 *  docs/archive/2026-06/newsheep/FINDINGS-s2a-ofci-dt.md (rev-2).
 *
 *  P-M1 (anti-vacuity): the call battery below is a COMMITTED FIXTURE derived
 *  from the recon's Q-S2a.1 inventory (the 21/14/3 enumerated names + the
 *  finddevice/getprop/nextprop query set) — it is NEVER iterated from the
 *  dispatch table's registered handlers, so unresolved==0 is not a tautology.
 *
 *  P-M2 (carve-out): the interrupt-map / interrupt-map-mask rows assert only
 *  that the query RESOLVES and getproplen is NON-FINAL; the tuple cell content
 *  is NEVER asserted (it is a Q-S2a.3 flagged-residue-to-S2b).
 *
 *  Honest scope (G2a.c): this proves the DT answers the OpenBIOS-observed set,
 *  NOT "real-Core99 coverage proven". Real-Core99 query closure + the
 *  interrupt-map VALUE + the §5-Q8 PIC input numbers are NAMED hand-offs to the
 *  first integration boot (A1) and S2b — out of S2a scope.
 */
#include "openfirmware_ci.h"
#include "dev_pci_config.h"
#include "sysdeps.h"
#include "main.h"
#include "video.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int n_pass = 0;
#define CHECK(cond) do { assert(cond); n_pass++; } while (0)

static inline of_cell P(const void *p) { return (of_cell)(uintptr_t)p; }
static uint32_t get_be32(const unsigned char *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8) | p[3];
}

/* Build + drive one CHRP CI array; returns rets[0]. */
static of_cell ci(of_ci_context *ctx, const char *svc, int n_args, int n_rets,
                  of_cell a0, of_cell a1, of_cell a2, of_cell a3, int *rc_out)
{
	of_cell arr[OF_CI_MAX_CELLS];
	memset(arr, 0, sizeof(arr));
	arr[0] = P(svc);
	arr[1] = (of_cell)n_args;
	arr[2] = (of_cell)n_rets;
	arr[3] = a0; arr[4] = a1; arr[5] = a2; arr[6] = a3;
	int rc = of_ci_callback(ctx, arr);
	if (rc_out) *rc_out = rc;
	return arr[3 + n_args];
}

/* =====================================================================
 * COMMITTED FIXTURE (P-M1) — derived from FINDINGS-s2a-ofci-dt.md Q-S2a.1,
 * NOT from the implementation's tables.
 * ===================================================================== */

static const char *const FIX_DIRECT_SERVICES[] = {
	"getprop", "getproplen", "finddevice", "close", "setprop", "open",
	"seek", "parent", "exit", "read", "package-to-path",
	"instance-to-package", "write", "instance-to-path", "peer", "test",
	"canon", "quiesce", "nextprop", "child", "claim",
};
static const char *const FIX_CALL_METHODS[] = {
	"read-blocks", "dimensions", "set-hybernot-flag", "claim", "get-key-map",
	"set-colors", "fill-rectangle", "draw-rectangle", "size",
	"instantiate-rtas", "block-size", "write-blocks", "translate", "map",
};
static const char *const FIX_INTERPRET_LITERALS[] = { "key?", "key", "reset-all" };

/* finddevice battery: the SHORT static spellings (ADV-1) the Trampoline issues,
 * plus the one dynamic concrete canonical boot path. */
static const char *const FIX_FINDDEVICE_PATHS[] = {
	"/chosen", "/aliases", "/", "/rtas", "/cpus/@0", "/cpus/@0/l2-cache",
	"/options", "/rom/macos",
	"/pci/mac-io/interrupt-controller",
	"/pci@f2000000/mac-io@c/ata-3@20000/cdrom@0",
};

/* getprop coverage battery: (short path, property) pairs. */
struct prop_q { const char *path; const char *prop; };
static const struct prop_q FIX_GETPROP[] = {
	{ "/",                                "model" },
	{ "/",                                "compatible" },
	{ "/",                                "#address-cells" },
	{ "/memory",                          "reg" },
	{ "/memory",                          "device_type" },
	{ "/AAPL,ROM",                        "reg" },
	{ "/cpus/@0",                         "device_type" },
	{ "/cpus/@0/l2-cache",                "cache-unified" },
	{ "/pci/mac-io",                      "reg" },
	{ "/pci/mac-io",                      "compatible" },
	{ "/pci/mac-io/interrupt-controller", "device_type" },
	{ "/pci/mac-io/interrupt-controller", "#interrupt-cells" },
	{ "/pci/mac-io/escc",                 "reg" },
	{ "/pci/mac-io/via-cuda",             "reg" },
	{ "/rom/macos",                       "AAPL,toolbox-parcels" },
	{ "/chosen",                          "bootpath" },
	{ "/display",                         "display-type" },
	{ "/ethernet",                        "device_type" },
	/* P-M3 PCI-config-probe over-provision (dynamic getprop family) */
	{ "/pci@f2000000/mac-io@c/ata-3@20000", "vendor-id" },
	{ "/pci@f2000000/mac-io@c/ata-3@20000", "device-id" },
	{ "/pci@f2000000/mac-io@c/ata-3@20000", "class-code" },
};

/* call-method recording double (one shared double, registered under all 14). */
static const char *cm_last_method;
static of_ihandle cm_last_ihandle;
static of_cell    cm_last_in[8];
static int        cm_last_n_in;
static int        cm_invocations;

static int cm_double(void *opaque, const char *method, of_ihandle ih,
                     const of_cell *in, int n_in, of_cell *out, int n_out)
{
	(void)opaque;
	cm_last_method = method;
	cm_last_ihandle = ih;
	cm_last_n_in = n_in;
	for (int i = 0; i < n_in && i < 8; i++) cm_last_in[i] = in[i];
	if (n_out >= 2) out[1] = 0xC0FFEE;   /* a method return value */
	cm_invocations++;
	return 0;                            /* catch-result OK */
}

/* recursive nextprop full-tree-walk (G2a.c runtime breadth, not static x1) */
static int walk_node(of_ci_context *ctx, of_phandle ph, int depth)
{
	int props = 0;
	char prev[64]; prev[0] = '\0';
	for (;;) {
		char buf[64]; buf[0] = '\0';
		int rc;
		of_cell r = ci(ctx, "nextprop", 3, 1, ph, P(prev), P(buf), 0, &rc);
		CHECK(rc == OF_CI_OK);
		if ((int)(int64_t)r != 1) break;
		props++;
		/* every enumerated prop must be answerable by getproplen */
		int len = of_dt_getproplen(ctx, ph, buf);
		CHECK(len >= 0);
		strcpy(prev, buf);
		if (props > 64) break; /* safety */
	}
	/* recurse children via the child/peer services */
	int nodes = 1;
	int crc;
	of_cell child = ci(ctx, "child", 1, 1, ph, 0, 0, 0, &crc);
	CHECK(crc == OF_CI_OK);
	of_phandle c = (of_phandle)child;
	while (c != OF_INVALID_PHANDLE && depth < 16) {
		nodes += walk_node(ctx, c, depth + 1);
		int prc;
		of_cell peer = ci(ctx, "peer", 1, 1, c, 0, 0, 0, &prc);
		CHECK(prc == OF_CI_OK);
		c = (of_phandle)peer;
	}
	return nodes;
}

static void check_escc_topology(void)
{
	/* Run in a fresh process: the OF feature gates cache their environment. */
	CHECK(setenv("NS_M18_OFCI_ESCC_TOPOLOGY", "1", 1) == 0);
	of_ci_context *ctx = of_ci_create_core99();
	CHECK(ctx != NULL);

	const char *const paths[] = {
		"/pci/mac-io/escc-legacy",
		"/pci/mac-io/escc-legacy/ch-a",
		"/pci/mac-io/escc-legacy/ch-b",
	};
	const char *const compatibles[] = { "chrp,es1", "chrp,es4", "chrp,es5" };
	for (int i = 0; i < 3; i++) {
		of_phandle ph = of_dt_finddevice(ctx, paths[i]);
		CHECK(ph != OF_INVALID_PHANDLE);
		char buf[32]; memset(buf, 0, sizeof(buf));
		int rc;
		of_cell len = ci(ctx, "getprop", 4, 1,
		                 ph, P("compatible"), P(buf), sizeof(buf), &rc);
		CHECK(rc == OF_CI_OK);
		CHECK((int64_t)len == (int)strlen(compatibles[i]) + 1);
		CHECK(strcmp(buf, compatibles[i]) == 0);
	}

	/* The two child interrupt specifiers are our actual OpenPIC wiring, encoded
	 * as big-endian {source, level-sense} pairs in the 2-cell domain. */
	const unsigned char expected_irq[2][8] = {
		{ 0, 0, 0, 0x25, 0, 0, 0, 1 },
		{ 0, 0, 0, 0x24, 0, 0, 0, 1 },
	};
	for (int i = 0; i < 2; i++) {
		of_phandle ph = of_dt_finddevice(ctx, paths[i + 1]);
		unsigned char buf[16]; memset(buf, 0, sizeof(buf));
		int rc;
		of_cell len = ci(ctx, "getprop", 4, 1,
		                 ph, P("interrupts"), P(buf), sizeof(buf), &rc);
		CHECK(rc == OF_CI_OK);
		CHECK((int64_t)len == 8);
		CHECK(memcmp(buf, expected_irq[i], 8) == 0);
	}

	/* The topology switch replaces, rather than duplicates, the flat node. */
	CHECK(of_dt_finddevice(ctx, "/pci/mac-io/escc") == OF_INVALID_PHANDLE);
	of_ci_destroy(ctx);
}

static void check_disk_bootdev_topology(void)
{
	/* Run in a fresh process: the OF feature gates cache their environment. */
	CHECK(setenv("NS_M18_DISK_BOOTDEV", "1", 1) == 0);
	of_ci_context *ctx = of_ci_create_core99();
	CHECK(ctx != NULL);

	static const char expected[] =
		"/pci@f2000000/mac-io@c/ata-3@20000/disk@1";
	of_phandle chosen = of_dt_finddevice(ctx, "/chosen");
	CHECK(chosen != OF_INVALID_PHANDLE);
	char path[128]; memset(path, 0, sizeof(path));
	int rc;
	of_cell len = ci(ctx, "getprop", 4, 1,
	                 chosen, P("bootpath"), P(path), sizeof(path), &rc);
	CHECK(rc == OF_CI_OK);
	CHECK((int64_t)len == (int)sizeof(expected));
	CHECK(strcmp(path, expected) == 0);
	CHECK(of_dt_finddevice(ctx, expected) != OF_INVALID_PHANDLE);
	CHECK(of_dt_finddevice(ctx,
	      "/pci@f2000000/mac-io@c/ata-3@20000/disk@0") == OF_INVALID_PHANDLE);

	of_ci_destroy(ctx);
}

/* Unit test for #3360 Stage 1 Item 2: deriving /chosen/bootpath from the
 * native NVRAM `common` (0x70) partition's `boot-device` variable. */
struct FakeNvramBank {
	uint8_t bank[8192];
	int snapshot_rc;
};

static int fake_nvram_snapshot(void *owner, uint8_t *logical8192)
{
	const FakeNvramBank *f = (const FakeNvramBank *)owner;
	if (f->snapshot_rc != 0) return f->snapshot_rc;
	memcpy(logical8192, f->bank, 8192);
	return 0;
}
static int fake_nvram_prepare(void *, uint32_t, const uint8_t *, size_t, void **) { return -1; }
static void *fake_nvram_persist(void *, void *) { return NULL; }
static int fake_nvram_finish(void *, void *) { return -1; }
static int fake_nvram_ack(void *, void *, bool) { return -1; }
static void fake_nvram_dispose(void *, void *, void *) {}
static void fake_nvram_execute(void *, void (*job)(void *), void *arg) { if (job) job(arg); }

static void write_chrp_part(uint8_t *bank, size_t at, uint8_t sig, size_t size,
                            const char *name)
{
	bank[at + 0] = sig;
	bank[at + 2] = (uint8_t)((size / 16u) >> 8);
	bank[at + 3] = (uint8_t)(size / 16u);
	memset(bank + at + 4, 0, 12);
	memcpy(bank + at + 4, name, strlen(name));
	unsigned sum = 0;
	for (size_t i = 0; i < 16; ++i) {
		if (i == 1) continue;
		sum += bank[at + i];
		sum = (sum & 0xffu) + (sum >> 8);
	}
	bank[at + 1] = (uint8_t)sum;
}

static void init_fake_nvram_common(FakeNvramBank *f, const uint8_t *payload,
                                   size_t payload_len)
{
	memset(f, 0, sizeof(*f));
	write_chrp_part(f->bank, 0x0000, 0x5a, 0x0020, "NewSheep");
	write_chrp_part(f->bank, 0x0020, 0x70, 0x0c10, "common");
	write_chrp_part(f->bank, 0x0c30, 0x7f, 0x13d0, "free");
	if (payload && payload_len) {
		CHECK(payload_len <= 0x0c10 - 16);
		memcpy(f->bank + 0x0030, payload, payload_len);
	}
}

static void expect_chosen_bootpath(of_ci_context *ctx, const char *want)
{
	of_phandle chosen = of_dt_finddevice(ctx, "/chosen");
	CHECK(chosen != OF_INVALID_PHANDLE);
	char got[128];
	memset(got, 0, sizeof(got));
	int rc = 0;
	of_cell len = ci(ctx, "getprop", 4, 1,
	                 chosen, P("bootpath"), P(got), sizeof(got), &rc);
	CHECK(rc == OF_CI_OK);
	CHECK((int64_t)len == (int)strlen(want) + 1);
	CHECK(strcmp(got, want) == 0);
}

static void check_nvram_boot_device(void)
{
	static const char static_bp[] = "/pci/mac-io/ata-3/atapi-disk@0:8";
	CHECK(setenv("NS_M18_DISK_BOOTDEV", "1", 1) == 0);
	CHECK(setenv("NS_M18_OFCI_BOOTPATH", static_bp, 1) == 0);

	FakeNvramBank fake;
	of_nvram_backend backend = {
		&fake, fake_nvram_snapshot, fake_nvram_prepare, fake_nvram_persist,
		fake_nvram_finish, fake_nvram_ack, fake_nvram_dispose,
		NULL, fake_nvram_execute
	};
	const of_ata_bus_topology atapi0_disk1 = {{ OF_ATA_DEV_ATAPI, OF_ATA_DEV_DISK }};
	const of_ata_bus_topology disk0_only   = {{ OF_ATA_DEV_DISK,  OF_ATA_DEV_NONE }};
	const of_ata_bus_topology disk0_atapi1 = {{ OF_ATA_DEV_DISK,  OF_ATA_DEV_ATAPI }};

	/* 1. Exact Mac OS 9.2.2 Startup Disk payload (leading 0x00 + \\:tbxi) -> unit 1 ATA slave */
	{
		static const uint8_t payload[] =
			"\0boot-device=/pci@f2000000/mac-io@0/ata-3@f3020000/@1:6,\\\\:tbxi\0"
			"boot-command=mac-boot\0boot-file=\0boot-args=\0ASVP=010717000600\0";
		init_fake_nvram_common(&fake, payload, sizeof(payload) - 1);
		of_ci_context *ctx = of_ci_create_core99_nvram_legacy_wire(&backend);
		CHECK(ctx != NULL);
		expect_chosen_bootpath(ctx, static_bp);
		CHECK(of_ci_apply_nvram_boot_device(ctx, &atapi0_disk1));
		expect_chosen_bootpath(ctx, "/pci/mac-io/ata-3/ata-disk@1:6");
		of_ci_destroy(ctx);
	}

	/* 2. Grafted two-partition ATA disk (unit 0 partition 7) */
	{
		static const uint8_t payload[] =
			"\0boot-device=/pci@f2000000/mac-io@0/ata-3@f3020000/@0:7,\\\\:tbxi\0";
		init_fake_nvram_common(&fake, payload, sizeof(payload) - 1);
		of_ci_context *ctx = of_ci_create_core99_nvram_legacy_wire(&backend);
		CHECK(ctx != NULL);
		CHECK(of_ci_apply_nvram_boot_device(ctx, &disk0_only));
		expect_chosen_bootpath(ctx, "/pci/mac-io/ata-3/ata-disk@0:7");
		of_ci_destroy(ctx);
	}

	/* 3. Optical CD on unit 0 and ATAPI slave on unit 1 */
	{
		static const uint8_t payload0[] =
			"boot-device=/pci/mac-io/ata-3/@0:8,\\\\:tbxi\0";
		init_fake_nvram_common(&fake, payload0, sizeof(payload0) - 1);
		of_ci_context *ctx = of_ci_create_core99_nvram_legacy_wire(&backend);
		CHECK(ctx != NULL);
		CHECK(of_ci_apply_nvram_boot_device(ctx, &atapi0_disk1));
		expect_chosen_bootpath(ctx, "/pci/mac-io/ata-3/atapi-disk@0:8");
		of_ci_destroy(ctx);

		static const uint8_t payload1[] =
			"boot-device=/pci@f2000000/mac-io@0/ata-3@f3020000/@1:8,\\\\:tbxi\0";
		init_fake_nvram_common(&fake, payload1, sizeof(payload1) - 1);
		ctx = of_ci_create_core99_nvram_legacy_wire(&backend);
		CHECK(ctx != NULL);
		CHECK(of_ci_apply_nvram_boot_device(ctx, &disk0_atapi1));
		expect_chosen_bootpath(ctx, "/pci/mac-io/ata-3/atapi-disk@1:8");
		of_ci_destroy(ctx);
	}

	/* A disk's partition can also be 8. Its ATA unit stays fixed after
	 * setup, including when another disc or an exchange disk is present. */
	{
		const char *setup_bp = "/pci/mac-io/ata-3/atapi-disk@1:8";
		setenv("NS_M18_OFCI_BOOTPATH", setup_bp, 1);
		const of_ata_bus_topology disks = {{OF_ATA_DEV_DISK, OF_ATA_DEV_DISK}};
		const of_ata_bus_topology *normal[] = {&disk0_only, &disk0_atapi1, &disks};
		const int parts[] = {6, 8};
		for (int part : parts) {
			char hd[64], expected[64];
			snprintf(hd, sizeof(hd), "boot-device=/pci/mac-io/ata-3/@0:%d", part);
			snprintf(expected, sizeof(expected), "/pci/mac-io/ata-3/ata-disk@0:%d", part);
			init_fake_nvram_common(&fake, (const uint8_t *)hd, strlen(hd) + 1);
			auto original = fake;
			setenv("NS_OS93_STARTUP", "installer", 1);
			of_ci_context *ctx = of_ci_create_core99_nvram_legacy_wire(&backend);
			CHECK(!of_ci_apply_nvram_boot_device(ctx, &disk0_atapi1, false));
			expect_chosen_bootpath(ctx, setup_bp);
			CHECK(of_ci_apply_nvram_boot_device(ctx, &disk0_atapi1, true));
			expect_chosen_bootpath(ctx, expected);
			of_ci_destroy(ctx);
			unsetenv("NS_OS93_STARTUP");
			for (auto topology : normal) {
				ctx = of_ci_create_core99_nvram_legacy_wire(&backend);
				CHECK(of_ci_apply_nvram_boot_device(ctx, topology));
				expect_chosen_bootpath(ctx, expected);
				of_ci_destroy(ctx);
			}
			CHECK(memcmp(original.bank, fake.bank, sizeof(fake.bank)) == 0);
			snprintf(hd, sizeof(hd), "boot-device=/pci/mac-io/ata-3/@1:%d", part);
			snprintf(expected, sizeof(expected), "/pci/mac-io/ata-3/atapi-disk@1:%d", part);
			init_fake_nvram_common(&fake, (const uint8_t *)hd, strlen(hd) + 1);
			ctx = of_ci_create_core99_nvram_legacy_wire(&backend);
			CHECK(of_ci_apply_nvram_boot_device(ctx, &disk0_atapi1));
			expect_chosen_bootpath(ctx, expected);
			of_ci_destroy(ctx);
		}
		setenv("NS_M18_OFCI_BOOTPATH", static_bp, 1);
	}

	/* 4. Multiple boot-device entries in common: last non-empty wins */
	{
		static const uint8_t payload[] =
			"\0boot-device=/pci/mac-io/ata-3/@0:8\0"
			"boot-device=/pci/mac-io/ata-3/@1:6,\\\\:tbxi\0";
		init_fake_nvram_common(&fake, payload, sizeof(payload) - 1);
		of_ci_context *ctx = of_ci_create_core99_nvram_legacy_wire(&backend);
		CHECK(ctx != NULL);
		CHECK(of_ci_apply_nvram_boot_device(ctx, &atapi0_disk1));
		expect_chosen_bootpath(ctx, "/pci/mac-io/ata-3/ata-disk@1:6");
		of_ci_destroy(ctx);
	}

	/* 5. Empty common partition (erased genesis): keep static bootpath */
	{
		init_fake_nvram_common(&fake, NULL, 0);
		of_ci_context *ctx = of_ci_create_core99_nvram_legacy_wire(&backend);
		CHECK(ctx != NULL);
		CHECK(!of_ci_apply_nvram_boot_device(ctx, &atapi0_disk1));
		expect_chosen_bootpath(ctx, static_bp);
		of_ci_destroy(ctx);
	}

	/* 6. Absent unit, unsupported bus, malformed unit/part, mismatched node, bad checksum */
	{
		static const char *const rejected[] = {
			"boot-device=/pci@f2000000/mac-io@0/ata-3@f3020000/@1:6,\\\\:tbxi",
			"boot-device=enet:0",
			"boot-device=/pci@f2000000/usb@1a/@0:1",
			"boot-device=/pci/mac-io/ata-3/@0:0",
			"boot-device=/pci/mac-io/ata-3/@0:999",
			"boot-device=/pci/mac-io/ata-3/@2:6",
			"boot-device=/pci/mac-io/ata-3/@0:abc",
			"boot-device=/pci/mac-io/ata-3/atapi-disk@0:6",
		};
		for (size_t i = 0; i < sizeof(rejected) / sizeof(rejected[0]); ++i) {
			init_fake_nvram_common(&fake, (const uint8_t *)rejected[i],
			                       strlen(rejected[i]) + 1);
			of_ci_context *ctx = of_ci_create_core99_nvram_legacy_wire(&backend);
			CHECK(ctx != NULL);
			CHECK(!of_ci_apply_nvram_boot_device(ctx, &disk0_only));
			expect_chosen_bootpath(ctx, static_bp);
			of_ci_destroy(ctx);
		}
		/* Bad CHRP checksum fails closed */
		static const uint8_t good[] = "\0boot-device=/pci/mac-io/ata-3/@0:7\0";
		init_fake_nvram_common(&fake, good, sizeof(good) - 1);
		fake.bank[0x0021] ^= 0xffu;
		of_ci_context *ctx = of_ci_create_core99_nvram_legacy_wire(&backend);
		CHECK(ctx != NULL);
		CHECK(!of_ci_apply_nvram_boot_device(ctx, &disk0_only));
		expect_chosen_bootpath(ctx, static_bp);
		of_ci_destroy(ctx);
		/* Snapshot failure fails closed */
		init_fake_nvram_common(&fake, good, sizeof(good) - 1);
		fake.snapshot_rc = -1;
		ctx = of_ci_create_core99_nvram_legacy_wire(&backend);
		CHECK(ctx != NULL);
		CHECK(!of_ci_apply_nvram_boot_device(ctx, &disk0_only));
		expect_chosen_bootpath(ctx, static_bp);
		of_ci_destroy(ctx);
		/* Non-NVRAM context returns false without altering static bootpath */
		ctx = of_ci_create_core99();
		CHECK(ctx != NULL);
		CHECK(!of_ci_apply_nvram_boot_device(ctx, &disk0_only));
		expect_chosen_bootpath(ctx, static_bp);
		of_ci_destroy(ctx);
	}
}

static void check_display_device_topology(bool pic_cells2)
{
	/* Run in a fresh process: the OF feature gates cache their environment. */
	CHECK(setenv("NS_M18_DISPLAY_DEVICE", "1", 1) == 0);
	CHECK(setenv("NS_M18_OFCI_IC_CELLS2", pic_cells2 ? "1" : "0", 1) == 0);
	screen_base = 0x81000000u;
	cur_mode = 0;
	VModes[0].viRowBytes = 800u * 4u;
	VModes[0].viXsize = 800;
	VModes[0].viYsize = 600;
	VModes[0].viAppleMode = APPLE_32_BIT;

	of_ci_context *ctx = of_ci_create_core99();
	CHECK(ctx != NULL);
	of_phandle video = of_dt_finddevice(ctx, "/pci@f2000000/video@e");
	CHECK(video != OF_INVALID_PHANDLE);
	CHECK(video == of_dt_finddevice(ctx, "/pci/video"));

	struct expected_prop {
		const char *name;
		const unsigned char *value;
		int len;
	};
	static const unsigned char name[] = "video";
	static const unsigned char type[] = "display";
	static const unsigned char compat[] = "NewSheep,Display";
	static const unsigned char model[] = "NewSheep Virtual Display";
	static const unsigned char vendor[] = {0x00,0x00,0x12,0x34};
	static const unsigned char device[] = {0x00,0x00,0x11,0x11};
	static const unsigned char klass[] = {0x00,0x03,0x00,0x00};
	static const unsigned char address[] = {
		0x81,0x00,0x00,0x00, 0x82,0x00,0x00,0x00
	};
	static const unsigned char interrupts[] = {0,0,0,1};
	static const unsigned char reg[] = {
		0x00,0x00,0x70,0x00, 0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0,
		0xc2,0x00,0x70,0x10, 0,0,0,0, 0x81,0,0,0, 0,0,0,0, 0x01,0,0,0,
		0x82,0x00,0x70,0x14, 0,0,0,0, 0x82,0,0,0, 0,0,0,0, 0,0,0x10,0,
	};
	static const unsigned char assigned[] = {
		0xc2,0x00,0x70,0x10, 0,0,0,0, 0x81,0,0,0, 0,0,0,0, 0x01,0,0,0,
		0x82,0x00,0x70,0x14, 0,0,0,0, 0x82,0,0,0, 0,0,0,0, 0,0,0x10,0,
	};
	static const expected_prop props[] = {
		{"name", name, sizeof(name)},
		{"device_type", type, sizeof(type)},
		{"compatible", compat, sizeof(compat)},
		{"model", model, sizeof(model)},
		{"vendor-id", vendor, sizeof(vendor)},
		{"device-id", device, sizeof(device)},
		{"class-code", klass, sizeof(klass)},
		{"AAPL,address", address, sizeof(address)},
		{"interrupts", interrupts, sizeof(interrupts)},
		{"reg", reg, sizeof(reg)},
		{"assigned-addresses", assigned, sizeof(assigned)},
	};
	for (unsigned i = 0; i < sizeof(props) / sizeof(props[0]); i++) {
		unsigned char buf[64]; memset(buf, 0, sizeof(buf));
		int rc;
		of_cell len = ci(ctx, "getprop", 4, 1, video, P(props[i].name),
		                 P(buf), sizeof(buf), &rc);
		CHECK(rc == OF_CI_OK);
		CHECK((int64_t)len == props[i].len);
		CHECK(memcmp(buf, props[i].value, props[i].len) == 0);
	}

	/* PCI-local INTA resolves through the UniNorth nexus to PIC source 0x1d. */
	of_phandle pci = of_dt_finddevice(ctx, "/pci@f2000000");
	of_phandle pic =
	    of_dt_finddevice(ctx, "/pci/mac-io/interrupt-controller");
	CHECK(pci != OF_INVALID_PHANDLE && pic != OF_INVALID_PHANDLE);
	{
		unsigned char buf[64]; memset(buf, 0, sizeof(buf));
		int rc;
		of_cell len = ci(ctx, "getprop", 4, 1, pci,
		                 P("#interrupt-cells"), P(buf), sizeof(buf), &rc);
		CHECK(rc == OF_CI_OK && len == 4 && get_be32(buf) == 1);
		len = ci(ctx, "getprop", 4, 1, pci,
		         P("interrupt-parent"), P(buf), sizeof(buf), &rc);
		CHECK(rc == OF_CI_OK && len == 4 && get_be32(buf) == pic);
		len = ci(ctx, "getprop", 4, 1, pci,
		         P("interrupt-map-mask"), P(buf), sizeof(buf), &rc);
		CHECK(rc == OF_CI_OK && len == 16);
		CHECK(get_be32(buf + 0) == 0x0000f800u);
		CHECK(get_be32(buf + 4) == 0 && get_be32(buf + 8) == 0 &&
		      get_be32(buf + 12) == 0);
		len = ci(ctx, "getprop", 4, 1, pci,
		         P("interrupt-map"), P(buf), sizeof(buf), &rc);
		const unsigned row_cells = pic_cells2 ? 7u : 6u;
		CHECK(rc == OF_CI_OK && len == (of_cell)(2u * row_cells * 4u));
		const uint32_t expected[2][7] = {
			{0x00007000u, 0, 0, 0, pic, 0x1d, 1},
			{0x0000d000u, 0, 0, 0, pic, 0x1d, 1},
		};
		for (unsigned row = 0; row < 2; row++)
			for (unsigned i = 0; i < row_cells; i++)
				CHECK(get_be32(buf + (row * row_cells + i) * 4) == expected[row][i]);
	}
	/* No-forge line: the runtime producer, not OF-CI, owns these identities. */
	CHECK(of_dt_getproplen(ctx, video, "AAPL,interrupts") < 0);
	CHECK(of_dt_getproplen(ctx, video, "driver-ist") < 0);

	of_phandle aliases = of_dt_finddevice(ctx, "/aliases");
	char screen[64]; memset(screen, 0, sizeof(screen));
	int rc;
	of_cell len = ci(ctx, "getprop", 4, 1, aliases, P("screen"),
	                 P(screen), sizeof(screen), &rc);
	CHECK(rc == OF_CI_OK);
	CHECK((int64_t)len == (int)sizeof("/pci@f2000000/video@e"));
	CHECK(strcmp(screen, "/pci@f2000000/video@e") == 0);

	/*
	 * The authoritative endpoint carries SheepShaver's generated native
	 * display driver; validate its PEF identity without duplicating the blob.
	 */
	int ndrv_len = of_dt_getproplen(
	    ctx, video, "driver,AAPL,MacOS,PowerPC");
	CHECK(ndrv_len > 40);
	unsigned char *ndrv = (unsigned char *)malloc((size_t)ndrv_len);
	CHECK(ndrv != NULL);
	len = ci(ctx, "getprop", 4, 1, video,
	         P("driver,AAPL,MacOS,PowerPC"), P(ndrv), ndrv_len, &rc);
	CHECK(rc == OF_CI_OK);
	CHECK((int64_t)len == ndrv_len);
	CHECK(memcmp(ndrv, "Joy!peffpwpc", 12) == 0);
	free(ndrv);
	of_ci_destroy(ctx);
}

static void check_ati_display_probe_topology(void)
{
	/*
	 * #331 keeps the measured identity and BAR2 follow-up default-off. Pin the
	 * absence of an invented compatible/inline NDRV, plus the exact coherent
	 * BAR2 tuple requested by the live disk fragment.
	 */
	CHECK(setenv("NS_M18_DISPLAY_DEVICE", "1", 1) == 0);
	CHECK(setenv("NS_M18_DEV_ATI", "1", 1) == 0);
	/*
	 * assigned-addresses is intentionally withheld until a real framebuffer
	 * exists. Supply the same fixture as the production-display test so this
	 * test measures ATI resource shape rather than accidentally exercising
	 * that independent no-forge guard.
	 */
	screen_base = 0x81000000u;
	cur_mode = 0;
	VModes[0].viRowBytes = 800u * 4u;
	VModes[0].viXsize = 800;
	VModes[0].viYsize = 600;
	VModes[0].viAppleMode = APPLE_32_BIT;
	of_ci_context *ctx = of_ci_create_core99();
	CHECK(ctx != NULL);
	of_phandle video =
	    of_dt_finddevice(ctx, "/pci@f2000000/ATY,Rage128Pk@e");
	CHECK(video != OF_INVALID_PHANDLE);

	struct expected_prop {
		const char *name;
		const char *value;
	};
	static const expected_prop props[] = {
		{"name", "ATY,Rage128Pk"},
		{"device_type", "display"},
		{"model", "ATY,Rage128Pro"},
	};
	for (unsigned i = 0; i < sizeof(props) / sizeof(props[0]); i++) {
		char buf[64]; memset(buf, 0, sizeof(buf));
		int rc;
		of_cell len = ci(ctx, "getprop", 4, 1, video, P(props[i].name),
		                 P(buf), sizeof(buf), &rc);
		CHECK(rc == OF_CI_OK);
		CHECK((int64_t)len == (int)strlen(props[i].value) + 1);
		CHECK(strcmp(buf, props[i].value) == 0);
	}
	unsigned char cell[4];
	int rc;
	of_cell len = ci(ctx, "getprop", 4, 1, video, P("vendor-id"),
	                 P(cell), sizeof(cell), &rc);
	CHECK(rc == OF_CI_OK && len == 4 &&
	      get_be32(cell) == PCI_ATI_DISPLAY_VENDOR_ID);
	len = ci(ctx, "getprop", 4, 1, video, P("device-id"),
	         P(cell), sizeof(cell), &rc);
	CHECK(rc == OF_CI_OK && len == 4 &&
	      get_be32(cell) == PCI_ATI_DISPLAY_DEVICE_ID);
	CHECK(of_dt_getproplen(ctx, video, "compatible") < 0);
	CHECK(of_dt_getproplen(ctx, video,
	      "driver,AAPL,MacOS,PowerPC") < 0);

	unsigned char bars[80]; memset(bars, 0, sizeof(bars));
	len = ci(ctx, "getprop", 4, 1, video, P("reg"),
	         P(bars), sizeof(bars), &rc);
	CHECK(rc == OF_CI_OK && len == 80);
	CHECK(get_be32(bars + 60) == (0x82000018u | (0x0eu << 11)));
	CHECK(get_be32(bars + 68) == PCI_ATI_DISPLAY_BAR2_BASE);
	CHECK(get_be32(bars + 76) == PCI_ATI_DISPLAY_BAR2_SIZE);

	memset(bars, 0, sizeof(bars));
	len = ci(ctx, "getprop", 4, 1, video, P("assigned-addresses"),
	         P(bars), sizeof(bars), &rc);
	CHECK(rc == OF_CI_OK && len == 60);
	CHECK(get_be32(bars + 40) == (0x82000018u | (0x0eu << 11)));
	CHECK(get_be32(bars + 48) == PCI_ATI_DISPLAY_BAR2_BASE);
	CHECK(get_be32(bars + 56) == PCI_ATI_DISPLAY_BAR2_SIZE);

	memset(bars, 0, sizeof(bars));
	len = ci(ctx, "getprop", 4, 1, video, P("AAPL,address"),
	         P(bars), sizeof(bars), &rc);
	CHECK(rc == OF_CI_OK && len == 12);
	CHECK(get_be32(bars + 8) == PCI_ATI_DISPLAY_BAR2_BASE);

	of_phandle aliases = of_dt_finddevice(ctx, "/aliases");
	char screen[64]; memset(screen, 0, sizeof(screen));
	len = ci(ctx, "getprop", 4, 1, aliases, P("screen"),
	         P(screen), sizeof(screen), &rc);
	CHECK(rc == OF_CI_OK);
	CHECK(strcmp(screen, "/pci@f2000000/ATY,Rage128Pk@e") == 0);
	/* Gate-off is the established single-nexus shape, byte-for-byte: no AGP
	 * root and the ATI function remains at 00:0e.0 on the main PCI bus. */
	CHECK(of_dt_finddevice(ctx, "/pci@f0000000") == OF_INVALID_PHANDLE);
	CHECK(of_dt_finddevice(ctx,
	      "/pci@f2000000/ATY,Rage128Pk@10") == OF_INVALID_PHANDLE);
	CHECK(of_dt_getproplen(ctx, video, "AGP_Master") < 0);
	CHECK(of_dt_getproplen(ctx, video, "AGP_Address_Block") < 0);
	of_ci_destroy(ctx);

	/* Round 28: the full ATI aperture gate replaces NewSheep's synthetic
	 * memory BAR1 with the authentic ATI topology: shared APER0/APER1 in BAR0,
	 * a 256-byte PCI-I/O BAR1 alias, then BAR2 registers. */
	CHECK(setenv("NS_M18_ATI_APERTURES", "1", 1) == 0);
	screen_base = PCI_ATI_DISPLAY_SCREEN_BASE;
	ctx = of_ci_create_core99();
	CHECK(ctx != NULL);
	video = of_dt_finddevice(ctx, "/pci@f2000000/ATY,Rage128Pk@e");
	CHECK(video != OF_INVALID_PHANDLE);

	memset(bars, 0, sizeof(bars));
	len = ci(ctx, "getprop", 4, 1, video, P("reg"),
	         P(bars), sizeof(bars), &rc);
	CHECK(rc == OF_CI_OK && len == 80);
	CHECK(get_be32(bars + 20) == (0xc2000010u | (0x0eu << 11)));
	CHECK(get_be32(bars + 28) == PCI_ATI_DISPLAY_BAR0_BASE);
	CHECK(get_be32(bars + 36) == PCI_ATI_DISPLAY_BAR0_SIZE);
	CHECK(get_be32(bars + 40) == (0x81000014u | (0x0eu << 11)));
	CHECK(get_be32(bars + 48) == PCI_ATI_DISPLAY_BAR1_BASE);
	CHECK(get_be32(bars + 56) == PCI_ATI_DISPLAY_BAR1_SIZE);
	CHECK(get_be32(bars + 60) == (0x82000018u | (0x0eu << 11)));
	CHECK(get_be32(bars + 68) == PCI_ATI_DISPLAY_BAR2_BASE);
	CHECK(get_be32(bars + 76) == PCI_ATI_DISPLAY_BAR2_SIZE);

	memset(bars, 0, sizeof(bars));
	len = ci(ctx, "getprop", 4, 1, video, P("assigned-addresses"),
	         P(bars), sizeof(bars), &rc);
	CHECK(rc == OF_CI_OK && len == 60);
	CHECK(get_be32(bars + 0) == (0xc2000010u | (0x0eu << 11)));
	CHECK(get_be32(bars + 8) == PCI_ATI_DISPLAY_BAR0_BASE);
	CHECK(get_be32(bars + 16) == PCI_ATI_DISPLAY_BAR0_SIZE);
	CHECK(get_be32(bars + 20) == (0x81000014u | (0x0eu << 11)));
	CHECK(get_be32(bars + 28) == PCI_ATI_DISPLAY_BAR1_BASE);
	CHECK(get_be32(bars + 36) == PCI_ATI_DISPLAY_BAR1_SIZE);
	CHECK(get_be32(bars + 40) == (0x82000018u | (0x0eu << 11)));
	CHECK(get_be32(bars + 48) == PCI_ATI_DISPLAY_BAR2_BASE);
	CHECK(get_be32(bars + 56) == PCI_ATI_DISPLAY_BAR2_SIZE);

	memset(bars, 0, sizeof(bars));
	len = ci(ctx, "getprop", 4, 1, video, P("AAPL,address"),
	         P(bars), sizeof(bars), &rc);
	CHECK(rc == OF_CI_OK && len == 12);
	CHECK(get_be32(bars + 0) == PCI_ATI_DISPLAY_SCREEN_BASE);
	CHECK(get_be32(bars + 4) == PCI_ATI_DISPLAY_BAR1_BASE);
	CHECK(get_be32(bars + 8) == PCI_ATI_DISPLAY_BAR2_BASE);
	len = ci(ctx, "getprop", 4, 1, video, P("address"),
	         P(bars), sizeof(bars), &rc);
	CHECK(rc == OF_CI_OK && len == 4);
	CHECK(get_be32(bars) == PCI_ATI_DISPLAY_SCREEN_BASE);
	of_ci_destroy(ctx);
}

static void check_ati_agp_topology(void)
{
	CHECK(setenv("NS_M18_DISPLAY_DEVICE", "1", 1) == 0);
	CHECK(setenv("NS_M18_DEV_ATI", "1", 1) == 0);
	CHECK(setenv("NS_M18_ATI_APERTURES", "1", 1) == 0);
	CHECK(setenv("NS_M18_ATI_AGP_TOPOLOGY", "1", 1) == 0);
	screen_base = PCI_ATI_DISPLAY_SCREEN_BASE;
	cur_mode = 0;
	VModes[0].viRowBytes = 800u * 2u;
	VModes[0].viXsize = 800;
	VModes[0].viYsize = 600;
	VModes[0].viAppleMode = APPLE_16_BIT;

	of_ci_context *ctx = of_ci_create_core99();
	CHECK(ctx != NULL);
	of_phandle main_pci = of_dt_finddevice(ctx, "/pci@f2000000");
	of_phandle agp_pci = of_dt_finddevice(ctx, "/pci@f0000000");
	of_phandle agp = of_dt_finddevice(ctx,
	                                "/pci@f0000000/uni-north-agp@b");
	of_phandle video = of_dt_finddevice(ctx,
	                                  "/pci@f0000000/ATY,Rage128Pk@10");
	of_phandle usb = of_dt_finddevice(ctx, "/pci@f2000000/usb@1a");
	of_phandle pic =
	    of_dt_finddevice(ctx, "/pci/mac-io/interrupt-controller");
	CHECK(main_pci != OF_INVALID_PHANDLE && agp_pci != OF_INVALID_PHANDLE);
	CHECK(agp != OF_INVALID_PHANDLE && video != OF_INVALID_PHANDLE);
	CHECK(usb != OF_INVALID_PHANDLE && pic != OF_INVALID_PHANDLE);
	CHECK(of_dt_finddevice(ctx,
	      "/pci@f2000000/ATY,Rage128Pk@e") == OF_INVALID_PHANDLE);

	/* Both modeled functions are direct children of the second UniNorth nexus;
	 * the identity function is a sibling, not a synthetic parent bus. */
	int rc;
	CHECK(ci(ctx, "parent", 1, 1, agp, 0, 0, 0, &rc) == agp_pci &&
	      rc == OF_CI_OK);
	CHECK(ci(ctx, "parent", 1, 1, video, 0, 0, 0, &rc) == agp_pci &&
	      rc == OF_CI_OK);

	unsigned char buf[128]; memset(buf, 0, sizeof(buf));
	of_cell len = ci(ctx, "getprop", 4, 1, agp_pci, P("reg"),
	                 P(buf), sizeof(buf), &rc);
	CHECK(rc == OF_CI_OK && len == 8);
	CHECK(get_be32(buf) == 0xf0000000u && get_be32(buf + 4) == 0x02000000u);
	len = ci(ctx, "getprop", 4, 1, agp_pci, P("compatible"),
	         P(buf), sizeof(buf), &rc);
	CHECK(rc == OF_CI_OK && len == sizeof("uni-north") &&
	      strcmp((const char *)buf, "uni-north") == 0);
	len = ci(ctx, "getprop", 4, 1, agp_pci, P("model"),
	         P(buf), sizeof(buf), &rc);
	CHECK(rc == OF_CI_OK && len == sizeof("AAPL,UniNorth") &&
	      strcmp((const char *)buf, "AAPL,UniNorth") == 0);
	len = ci(ctx, "getprop", 4, 1, agp_pci, P("#address-cells"),
	         P(buf), sizeof(buf), &rc);
	CHECK(rc == OF_CI_OK && len == 4 && get_be32(buf) == 3);
	len = ci(ctx, "getprop", 4, 1, agp_pci, P("#size-cells"),
	         P(buf), sizeof(buf), &rc);
	CHECK(rc == OF_CI_OK && len == 4 && get_be32(buf) == 2);
	len = ci(ctx, "getprop", 4, 1, agp_pci, P("bus-range"),
	         P(buf), sizeof(buf), &rc);
	CHECK(rc == OF_CI_OK && len == 8 && get_be32(buf) == 0 &&
	      get_be32(buf + 4) == 0);
	len = ci(ctx, "getprop", 4, 1, agp_pci, P("ranges"),
	         P(buf), sizeof(buf), &rc);
	CHECK(rc == OF_CI_OK && len == 72);
	CHECK(get_be32(buf + 0) == 0x01000000u &&
	      get_be32(buf + 8) == 0 && get_be32(buf + 12) == 0xf0000000u &&
	      get_be32(buf + 20) == 0x00800000u);
	CHECK(get_be32(buf + 24) == 0x02000000u &&
	      get_be32(buf + 32) == PCI_ATI_DISPLAY_BAR0_BASE &&
	      get_be32(buf + 36) == PCI_ATI_DISPLAY_BAR0_BASE &&
	      get_be32(buf + 44) == PCI_ATI_DISPLAY_BAR0_SIZE);
	CHECK(get_be32(buf + 48) == 0x02000000u &&
	      get_be32(buf + 56) == PCI_ATI_DISPLAY_BAR2_BASE &&
	      get_be32(buf + 60) == PCI_ATI_DISPLAY_BAR2_BASE &&
	      get_be32(buf + 68) == PCI_ATI_DISPLAY_BAR2_SIZE);

	/* The bridge identity is the measured PowerBook shape. */
	len = ci(ctx, "getprop", 4, 1, agp, P("vendor-id"),
	         P(buf), sizeof(buf), &rc);
	CHECK(rc == OF_CI_OK && len == 4 && get_be32(buf) == 0x106b);
	len = ci(ctx, "getprop", 4, 1, agp, P("device-id"),
	         P(buf), sizeof(buf), &rc);
	CHECK(rc == OF_CI_OK && len == 4 && get_be32(buf) == 0x34);
	len = ci(ctx, "getprop", 4, 1, agp, P("class-code"),
	         P(buf), sizeof(buf), &rc);
	CHECK(rc == OF_CI_OK && len == 4 && get_be32(buf) == 0x00060000u);
	len = ci(ctx, "getprop", 4, 1, agp, P("reg"),
	         P(buf), sizeof(buf), &rc);
	CHECK(rc == OF_CI_OK && len == 20 && get_be32(buf) == 0x00005800u);
	CHECK(of_dt_getproplen(ctx, agp, "assigned-addresses") == 0);
	/* Empty properties are boolean identities, exactly as on the oracle tree. */
	CHECK(of_dt_getproplen(ctx, agp, "AGP_Target") == 0);
	CHECK(of_dt_getproplen(ctx, video, "AGP_Master") == 0);
	len = ci(ctx, "getprop", 4, 1, video, P("AGP_Address_Block"),
	         P(buf), sizeof(buf), &rc);
	CHECK(len == 4);
	CHECK(rc == OF_CI_OK && get_be32(buf) == 0x02000000u);

	/* Main PCI retains only its USB row; ATI slot 0x10 has its own nexus and
	 * QEMU-derived source-0x1b route. */
	len = ci(ctx, "getprop", 4, 1, main_pci, P("interrupt-map"),
	         P(buf), sizeof(buf), &rc);
	CHECK(rc == OF_CI_OK && len == 28);
	CHECK(get_be32(buf + 0) == 0x0000d000u);
	CHECK(get_be32(buf + 16) == pic && get_be32(buf + 20) == 0x1d &&
	      get_be32(buf + 24) == 1);
	len = ci(ctx, "getprop", 4, 1, agp_pci, P("interrupt-map"),
	         P(buf), sizeof(buf), &rc);
	CHECK(rc == OF_CI_OK && len == 28);
	CHECK(get_be32(buf + 0) == 0x00008000u);
	CHECK(get_be32(buf + 16) == pic && get_be32(buf + 20) == 0x1b &&
	      get_be32(buf + 24) == 1);
	/* The PCI nexus route is not sufficient by itself: the OpenPIC identity
	 * map must also let the ROM configure the newly drivable source. The AGP
	 * row is appended so all seven gate-off rows retain their byte order. */
	unsigned char pic_map[200]; memset(pic_map, 0, sizeof(pic_map));
	len = ci(ctx, "getprop", 4, 1, pic, P("interrupt-map"),
	         P(pic_map), sizeof(pic_map), &rc);
	CHECK(rc == OF_CI_OK && len == 160);
	CHECK(get_be32(pic_map + 140) == 0x1b &&
	      get_be32(pic_map + 144) == 1 &&
	      get_be32(pic_map + 148) == pic &&
	      get_be32(pic_map + 152) == 0x1b &&
	      get_be32(pic_map + 156) == 1);

	/* Every PCI-encoded ATI tuple now names 00:10.0. */
	len = ci(ctx, "getprop", 4, 1, video, P("reg"),
	         P(buf), sizeof(buf), &rc);
	CHECK(rc == OF_CI_OK && len == 80);
	for (unsigned off = 0; off < 80; off += 20)
		CHECK((get_be32(buf + off) & 0x0000f800u) == 0x00008000u);
	len = ci(ctx, "getprop", 4, 1, video, P("assigned-addresses"),
	         P(buf), sizeof(buf), &rc);
	CHECK(rc == OF_CI_OK && len == 60);
	for (unsigned off = 0; off < 60; off += 20)
		CHECK((get_be32(buf + off) & 0x0000f800u) == 0x00008000u);

	of_phandle aliases = of_dt_finddevice(ctx, "/aliases");
	len = ci(ctx, "getprop", 4, 1, aliases, P("screen"),
	         P(buf), sizeof(buf), &rc);
	CHECK(rc == OF_CI_OK &&
	      len == sizeof("/pci@f0000000/ATY,Rage128Pk@10"));
	CHECK(strcmp((const char *)buf,
	             "/pci@f0000000/ATY,Rage128Pk@10") == 0);

	/* No-forge line: runtime DriverServices remains the sole producer. */
	CHECK(of_dt_getproplen(ctx, video, "AAPL,interrupts") < 0);
	CHECK(of_dt_getproplen(ctx, video, "driver-ist") < 0);
	of_ci_destroy(ctx);

	/* R100 QD keeps the established node shape but publishes its measured
	 * resource masks. The NDRV consumes AAPL,address ordinal zero as BAR0 and
	 * derives the APER1 scanout itself; plain address remains that scanout. */
	CHECK(setenv("NS_EXPERIMENTAL_ATI_R100_IDENTITY", "1", 1) == 0);
	screen_base = PCI_ATI_R100_SCREEN_BASE;
	ctx = of_ci_create_core99();
	CHECK(ctx != NULL);
	video = of_dt_finddevice(ctx, "/pci@f0000000/ATY,Rage6ag@10");
	CHECK(video != OF_INVALID_PHANDLE);
	memset(buf, 0, sizeof(buf));
	len = ci(ctx, "getprop", 4, 1, video, P("reg"),
	         P(buf), sizeof(buf), &rc);
	CHECK(rc == OF_CI_OK && len == 80);
	CHECK(get_be32(buf + 36) == PCI_ATI_R100_BAR0_SIZE);
	CHECK(get_be32(buf + 68) == PCI_ATI_DISPLAY_BAR2_BASE &&
	      get_be32(buf + 76) == PCI_ATI_R100_BAR2_SIZE);
	memset(buf, 0, sizeof(buf));
	len = ci(ctx, "getprop", 4, 1, video, P("AAPL,address"),
	         P(buf), sizeof(buf), &rc);
	CHECK(rc == OF_CI_OK && len == 12);
	CHECK(get_be32(buf) == PCI_ATI_DISPLAY_BAR0_BASE);
	len = ci(ctx, "getprop", 4, 1, video, P("address"),
	         P(buf), sizeof(buf), &rc);
	CHECK(rc == OF_CI_OK && len == 4 &&
	      get_be32(buf) == PCI_ATI_R100_SCREEN_BASE);
	CHECK(of_dt_getproplen(ctx, video, "compatible") < 0);
	of_ci_destroy(ctx);
	CHECK(unsetenv("NS_EXPERIMENTAL_ATI_R100_IDENTITY") == 0);

	/* The Ps control publishes only ROM-proven identity strings unless the
	 * caller separately supplies its own NDRV. Pin that bounded contract so a
	 * future refactor cannot invent numeric ROM state or a Sheep driver. */
	CHECK(unsetenv("NS_EXPERIMENTAL_ATI_RAGE128PS_NDRV") == 0);
	CHECK(setenv("NS_EXPERIMENTAL_ATI_RAGE128PS_IDENTITY", "1", 1) == 0);
	screen_base = PCI_ATI_DISPLAY_SCREEN_BASE;
	ctx = of_ci_create_core99();
	CHECK(ctx != NULL);
	video = of_dt_finddevice(ctx,
	                         "/pci@f0000000/ATY,Rage128Ps@10");
	CHECK(video != OF_INVALID_PHANDLE);
	struct ps_expected_prop { const char *name; const char *value; };
	static const ps_expected_prop ps_props[] = {
		{"name", "ATY,Rage128Ps"},
		{"model", "ATY,Rage128Pro"},
		{"compatible", "ATY,Rage128Ps"},
		{"ATY,Rom#", "113-63001-110"},
		{"ATY,Card#", "109-63000-00"},
		{"ATY,Fcode", "1.70"},
	};
	for (unsigned i = 0; i < sizeof(ps_props) / sizeof(ps_props[0]); i++) {
		memset(buf, 0, sizeof(buf));
		len = ci(ctx, "getprop", 4, 1, video, P(ps_props[i].name),
		         P(buf), sizeof(buf), &rc);
		CHECK(rc == OF_CI_OK);
		CHECK((int64_t)len == (int)strlen(ps_props[i].value) + 1);
		CHECK(strcmp((const char *)buf, ps_props[i].value) == 0);
	}
	len = ci(ctx, "getprop", 4, 1, video, P("device-id"),
	         P(buf), sizeof(buf), &rc);
	CHECK(rc == OF_CI_OK && len == 4 &&
	      get_be32(buf) == PCI_ATI_RAGE128PF_DISPLAY_DEVICE_ID);
	/* Do not invent numeric ROM state just to satisfy a consumer: the available
	 * OEM dump proves the strings above but not runtime ATY status/flag cells. */
	CHECK(of_dt_getproplen(ctx, video, "ATY,Flags") < 0);
	CHECK(of_dt_getproplen(ctx, video, "ATY,Status") < 0);
	CHECK(of_dt_getproplen(ctx, video,
	      "driver,AAPL,MacOS,PowerPC") < 0);
	CHECK(of_dt_finddevice(ctx,
	      "/pci@f0000000/ATY,Rage128Pk@10") == OF_INVALID_PHANDLE);
	CHECK(of_dt_finddevice(ctx,
	      "/pci@f0000000/ATY,Rage6ag@10") == OF_INVALID_PHANDLE);
	aliases = of_dt_finddevice(ctx, "/aliases");
	memset(buf, 0, sizeof(buf));
	len = ci(ctx, "getprop", 4, 1, aliases, P("screen"),
	         P(buf), sizeof(buf), &rc);
	CHECK(rc == OF_CI_OK &&
	      len == sizeof("/pci@f0000000/ATY,Rage128Ps@10"));
	CHECK(strcmp((const char *)buf,
	             "/pci@f0000000/ATY,Rage128Ps@10") == 0);
	of_ci_destroy(ctx);

	/* Both selectors are invalid configuration, but their deterministic R100
	 * precedence must agree with PCI selection and the config fingerprint. */
	CHECK(setenv("NS_EXPERIMENTAL_ATI_R100_IDENTITY", "1", 1) == 0);
	ctx = of_ci_create_core99();
	CHECK(ctx != NULL);
	video = of_dt_finddevice(ctx, "/pci@f0000000/ATY,Rage6ag@10");
	CHECK(video != OF_INVALID_PHANDLE);
	CHECK(of_dt_finddevice(ctx,
	      "/pci@f0000000/ATY,Rage128Ps@10") == OF_INVALID_PHANDLE);
	len = ci(ctx, "getprop", 4, 1, video, P("device-id"),
	         P(buf), sizeof(buf), &rc);
	CHECK(rc == OF_CI_OK && len == 4 &&
	      get_be32(buf) == PCI_ATI_R100_DISPLAY_DEVICE_ID);
	of_ci_destroy(ctx);
	CHECK(unsetenv("NS_EXPERIMENTAL_ATI_R100_IDENTITY") == 0);
	CHECK(unsetenv("NS_EXPERIMENTAL_ATI_RAGE128PS_IDENTITY") == 0);
}

/* #2670 B2: NS_NW_GMAC authors the QEMU/OpenBIOS-shaped GMAC PCI function,
 * routes its INTA to OpenPIC 0x1c through the bridge map, and retires the
 * device-less root /ethernet placeholder so only one network node exists. */
static void check_gmac_topology(void)
{
	CHECK(setenv("NS_NW_GMAC", "1", 1) == 0);
	of_ci_context *ctx = of_ci_create_core99();
	CHECK(ctx != NULL);
	of_phandle pci = of_dt_finddevice(ctx, "/pci@f2000000");
	of_phandle eth = of_dt_finddevice(ctx, "/pci@f2000000/ethernet@d");
	of_phandle pic = of_dt_finddevice(ctx, "/pci/mac-io/interrupt-controller");
	CHECK(pci != OF_INVALID_PHANDLE && eth != OF_INVALID_PHANDLE &&
	      pic != OF_INVALID_PHANDLE);
	CHECK(of_dt_finddevice(ctx, "/ethernet") == OF_INVALID_PHANDLE);
	int rc;
	CHECK(ci(ctx, "parent", 1, 1, eth, 0, 0, 0, &rc) == pci && rc == OF_CI_OK);

	struct expected_prop { const char *name; const unsigned char *value; int len; };
	static const unsigned char name[] = "ethernet";
	static const unsigned char type[] = "network";
	static const unsigned char compat[] = "gmac";
	static const unsigned char vendor[] = {0,0,0x10,0x6b};
	static const unsigned char device[] = {0,0,0,0x21};
	static const unsigned char rev[] = {0,0,0,1};
	static const unsigned char klass[] = {0,0x02,0,0};
	static const unsigned char one[] = {0,0,0,1};
	static const unsigned char grant[] = {0,0,0,0x40};
	static const unsigned char mac[] = {0x52,0x54,0x00,0x12,0x34,0x56};
	static const unsigned char reg[] = {
		0x00,0x00,0x68,0x00, 0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0,
		0x02,0x00,0x68,0x10, 0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0x20,0,0,
	};
	static const unsigned char assigned[] = {
		0x82,0x00,0x68,0x10, 0,0,0,0, 0x8a,0,0,0, 0,0,0,0, 0,0x20,0,0,
	};
	static const expected_prop props[] = {
		{"name", name, sizeof(name)},
		{"device_type", type, sizeof(type)},
		{"compatible", compat, sizeof(compat)},
		{"vendor-id", vendor, sizeof(vendor)},
		{"device-id", device, sizeof(device)},
		{"revision-id", rev, sizeof(rev)},
		{"class-code", klass, sizeof(klass)},
		{"interrupts", one, sizeof(one)},
		{"min-grant", grant, sizeof(grant)},
		{"max-latency", grant, sizeof(grant)},
		{"local-mac-address", mac, sizeof(mac)},
		{"reg", reg, sizeof(reg)},
		{"assigned-addresses", assigned, sizeof(assigned)},
	};
	for (unsigned i = 0; i < sizeof(props) / sizeof(props[0]); i++) {
		unsigned char buf[64]; memset(buf, 0, sizeof(buf));
		of_cell len = ci(ctx, "getprop", 4, 1, eth, P(props[i].name),
		                 P(buf), sizeof(buf), &rc);
		CHECK(rc == OF_CI_OK);
		CHECK((int64_t)len == props[i].len);
		CHECK(memcmp(buf, props[i].value, props[i].len) == 0);
	}
	CHECK(of_dt_getproplen(ctx, eth, "AAPL,interrupts") < 0);  /* as OpenBIOS */
	CHECK(of_dt_getproplen(ctx, eth, "fast-back-to-back") == 0);

	/* The bridge map carries a slot-0x0d row resolving to PIC source 0x1c. */
	unsigned char buf[256]; memset(buf, 0, sizeof(buf));
	of_cell len = ci(ctx, "getprop", 4, 1, pci, P("interrupt-map"),
	                 P(buf), sizeof(buf), &rc);
	CHECK(rc == OF_CI_OK && len > 0);
	const unsigned row_cells = 7u;   /* NS_M18_OFCI_IC_CELLS2 fixture is on */
	CHECK((unsigned)len % (row_cells * 4u) == 0);
	bool found = false;
	for (unsigned r = 0; r < (unsigned)len / (row_cells * 4u); r++) {
		const unsigned char *row = buf + r * row_cells * 4u;
		if (get_be32(row) == 0x6800u) {
			found = true;
			CHECK(get_be32(row + 16) == (uint32_t)pic);
			CHECK(get_be32(row + 20) == 0x1cu && get_be32(row + 24) == 1u);
		}
	}
	CHECK(found);
	of_ci_destroy(ctx);
}

/* Guest-supplied instance handles must be bounds-checked as unsigned cells.
 * The shim zero-extends each 32-bit guest cell, so 0x80000000 and 0xffffffff
 * are guest-reachable; a signed `(int)ih <= n_ihandles` check accepted them
 * and indexed ihandles[]/ih_pos[] gigabytes past the table. A 64-bit cell
 * with high bits set can only come from a host caller, but it used to be
 * truncated to a small valid handle and alias that instance.
 *
 * `only` limits the run to one service so a pre-fix crash can be attributed
 * to that site; NULL runs every case. Runs in its own process because the
 * disk-serve and path gates cache their environment on first use. */
/* Test-only hook (openfirmware_ci.cpp, built with NS_OFCI_TEST_HOOKS for this
 * binary only): puts a node in the slot handle n_ihandles+1 would index. */
bool of_ci_test_stale_ihandle_slot(of_ci_context *ctx, of_phandle ph);

/* call-method backend double: records the handle the dispatcher passed. */
static of_ihandle s_probe_ih;
static int s_probe_calls;
static int probe_method(void *, const char *, of_ihandle ih, const of_cell *, int,
                        of_cell *, int)
{
	s_probe_ih = ih;
	s_probe_calls++;
	return 0;
}

/* Every service must reject `b` without touching the valid handle `ih`'s
 * cursor or any caller buffer. */
static void expect_rejected(of_ci_context *ctx, of_cell b, const char *only)
{
	int rc;
	if (!only || !strcmp(only, "instance-to-package"))
		CHECK(ci(ctx, "instance-to-package", 1, 1, b, 0, 0, 0, &rc)
		      == OF_INVALID_PHANDLE && rc == OF_CI_OK);
	if (!only || !strcmp(only, "instance-to-path")) {
		char poison[16]; memset(poison, 'X', sizeof(poison));
		CHECK(ci(ctx, "instance-to-path", 3, 1, b, P(poison), sizeof(poison),
		         0, &rc) == 0 && rc == OF_CI_OK);
		for (char c : poison) CHECK(c == 'X');
	}
	if (!only || !strcmp(only, "seek"))
		CHECK(ci(ctx, "seek", 3, 1, b, 0, 64, 0, &rc) == 0 && rc == OF_CI_OK);
	if (!only || !strcmp(only, "read")) {
		unsigned char poison[8]; memset(poison, 0xA5, sizeof(poison));
		CHECK(ci(ctx, "read", 3, 1, b, P(poison), sizeof(poison), 0, &rc) == 0
		      && rc == OF_CI_OK);
		for (unsigned char c : poison) CHECK(c == 0xA5);
	}
	if (!only || !strcmp(only, "call-method")) {
		/* The unbacked-method trace resolves the handle only to name it. */
		CHECK(setenv("NS_OFCI_TRACE", "1", 1) == 0);
		ci(ctx, "call-method", 2, 1, P("ns-unbacked-method"), b, 0, 0, &rc);
		CHECK(rc == OF_CI_FAIL);
		CHECK(unsetenv("NS_OFCI_TRACE") == 0);
	}
}

static void check_bad_ihandles(const char *only)
{
	char media[] = "/tmp/test_ofci_badih.XXXXXX";
	int fd = mkstemp(media);
	CHECK(fd >= 0);
	unsigned char bytes[1024];
	for (unsigned i = 0; i < sizeof(bytes); i++) bytes[i] = (unsigned char)(i * 7 + 3);
	CHECK(write(fd, bytes, sizeof(bytes)) == (ssize_t)sizeof(bytes));
	close(fd);
	CHECK(setenv("NS_M18_DISK_BOOTDEV", "1", 1) == 0);
	CHECK(setenv("NS_M18_DISK_SERVE", "1", 1) == 0);
	CHECK(setenv("NS_M18_DISK_ISO", media, 1) == 0);
	CHECK(unsetenv("NS_OFCI_TRACE") == 0);

	of_ci_context *ctx = of_ci_create_core99();
	CHECK(ctx != NULL);
	static const char disk_path[] = "/pci@f2000000/mac-io@c/ata-3@20000/disk@1";
	of_phandle disk_ph = of_dt_finddevice(ctx, disk_path);
	CHECK(disk_ph != OF_INVALID_PHANDLE);
	int rc;
	of_cell ih = ci(ctx, "open", 1, 1, P(disk_path), 0, 0, 0, &rc);
	CHECK(rc == OF_CI_OK && ih != OF_INVALID_IHANDLE);
	/* A registered method also makes n_methods, the word just below
	 * ihandles[0] in the context, non-zero. A bound that admitted handle 0
	 * would index ihandles[-1] and dereference that word as a node (a crash
	 * in the plain build); with no method registered it read as NULL and the
	 * missing lower bound went unseen. */
	CHECK(of_ci_register_method(ctx, "ns-ih-probe", probe_method, NULL));

	/* Positive controls: a valid handle still resolves at every service. */
	CHECK(ci(ctx, "instance-to-package", 1, 1, ih, 0, 0, 0, &rc) == disk_ph);
	char path[96]; memset(path, 0, sizeof(path));
	CHECK(ci(ctx, "instance-to-path", 3, 1, ih, P(path), sizeof(path), 0, &rc)
	      == sizeof(disk_path) - 1);
	CHECK(strcmp(path, disk_path) == 0);
	CHECK(ci(ctx, "seek", 3, 1, ih, 0, 512, 0, &rc) == 0 && rc == OF_CI_OK);
	unsigned char got[4];
	CHECK(ci(ctx, "read", 3, 1, ih, P(got), sizeof(got), 0, &rc) == sizeof(got));
	CHECK(memcmp(got, bytes + 512, sizeof(got)) == 0);   /* cursor now 516 */

	const of_cell bad[] = {
		0, (of_cell)ih + 1, 9999, 0x7fffffffU, 0x80000000U, 0xffffffffU,
		(of_cell)UINT64_C(0x100000000) | ih,     /* would alias ih if truncated */
		~(of_cell)0,
	};
	for (of_cell b : bad) expect_rejected(ctx, b, only);
	/* No bad handle moved or reused the valid instance's cursor. */
	CHECK(ci(ctx, "read", 3, 1, ih, P(got), sizeof(got), 0, &rc) == sizeof(got));
	CHECK(memcmp(got, bytes + 516, sizeof(got)) == 0);

	/* call-method backends take a 32-bit of_ihandle. A 64-bit cell that does
	 * not fit must reach them as the invalid handle, not truncated to ih. */
	if (!only || !strcmp(only, "call-method")) {
		s_probe_calls = 0;
		ci(ctx, "call-method", 2, 1, P("ns-ih-probe"), ih, 0, 0, &rc);
		CHECK(rc == OF_CI_OK && s_probe_calls == 1 && s_probe_ih == (of_ihandle)ih);
		ci(ctx, "call-method", 2, 1, P("ns-ih-probe"),
		   (of_cell)UINT64_C(0x100000000) | ih, 0, 0, &rc);
		CHECK(rc == OF_CI_OK && s_probe_calls == 2 && s_probe_ih == OF_INVALID_IHANDLE);
	}

	/* Boundary, partial table: handle n_ihandles+1 is rejected even when its
	 * slot holds a real node. Production leaves that slot NULL, which is why
	 * an off-by-one or a bound of the table capacity (64) went undetected;
	 * the test hook stands in for a closed-and-forgotten instance. */
	{
		of_ci_context *c2 = of_ci_create_core99();
		CHECK(c2 != NULL);
		of_cell h = ci(c2, "open", 1, 1, P(disk_path), 0, 0, 0, &rc);
		CHECK(rc == OF_CI_OK && h != OF_INVALID_IHANDLE);
		CHECK(of_ci_test_stale_ihandle_slot(c2, disk_ph));
		CHECK(ci(c2, "instance-to-package", 1, 1, h, 0, 0, 0, &rc) == disk_ph);
		expect_rejected(c2, h + 1, only);
		of_ci_destroy(c2);
	}

	/* Boundary, full table: with all 64 slots open, handle 64 must still
	 * resolve and handle 65 must not. ihandles[64] would be the first word past
	 * the table, ih_pos[0]: the cursor of handle 1, which is always /memory
	 * (opened at create), and no service moves that cursor today, so it reads
	 * as NULL. The partial-table case above is what pins the off-by-one; this
	 * one pins the capacity edge. */
	{
		of_ci_context *c3 = of_ci_create_core99();
		CHECK(c3 != NULL);
		of_cell first = ci(c3, "open", 1, 1, P(disk_path), 0, 0, 0, &rc);
		CHECK(rc == OF_CI_OK && first != OF_INVALID_IHANDLE);
		of_cell last = first;
		for (int i = 0; i < 100; i++) {
			of_cell h = ci(c3, "open", 1, 1, P(disk_path), 0, 0, 0, &rc);
			if (h == OF_INVALID_IHANDLE) break;
			last = h;
		}
		CHECK(last == 64);   /* OF_MAX_IHANDLES; open now refuses */
		CHECK(ci(c3, "seek", 3, 1, first, 0, 512, 0, &rc) == 0 && rc == OF_CI_OK);
		CHECK(ci(c3, "instance-to-package", 1, 1, last, 0, 0, 0, &rc) == disk_ph);
		expect_rejected(c3, last + 1, only);
		expect_rejected(c3, 0, only);
		/* The disk handle's cursor is still 512. */
		CHECK(ci(c3, "read", 3, 1, first, P(got), sizeof(got), 0, &rc) == sizeof(got));
		CHECK(memcmp(got, bytes + 512, sizeof(got)) == 0);
		of_ci_destroy(c3);
	}

	/* An empty property (setprop with no bytes stores data=NULL, len=0) reads
	 * back as length 0 without touching the buffer or passing NULL to memcpy. */
	if (!only || !strcmp(only, "getprop")) {
		of_phandle chosen = of_dt_finddevice(ctx, "/chosen");
		CHECK(ci(ctx, "setprop", 4, 1, chosen, P("ns-empty"), 0, 0, &rc) == 0);
		unsigned char poison[8]; memset(poison, 0x5A, sizeof(poison));
		CHECK(ci(ctx, "getprop", 4, 1, chosen, P("ns-empty"), P(poison),
		         sizeof(poison), &rc) == 0 && rc == OF_CI_OK);
		for (unsigned char c : poison) CHECK(c == 0x5A);
	}

	of_ci_destroy(ctx);
	unlink(media);
}

/* Test-only hook (openfirmware_ci.cpp, NS_OFCI_TEST_HOOKS): inject a one-shot
 * OOM on the next setprop (1=data malloc, 2=strdup, 3=node_add_prop calloc). */
void of_ci_test_fail_next_setprop_alloc(int fail_kind);

static void check_bounds(const char *only)
{
	char media[] = "/tmp/test_ofci_bounds.XXXXXX";
	int fd = mkstemp(media);
	CHECK(fd >= 0);
	unsigned char bytes[1024];
	for (unsigned i = 0; i < sizeof(bytes); i++)
		bytes[i] = (unsigned char)(i * 11 + 5);
	CHECK(write(fd, bytes, sizeof(bytes)) == (ssize_t)sizeof(bytes));
	close(fd);
	CHECK(setenv("NS_M18_DISK_BOOTDEV", "1", 1) == 0);
	CHECK(setenv("NS_M18_DISK_SERVE", "1", 1) == 0);
	CHECK(setenv("NS_M18_DISK_ISO", media, 1) == 0);
	CHECK(unsetenv("NS_OFCI_TRACE") == 0);

	of_ci_context *ctx = of_ci_create_core99();
	CHECK(ctx != NULL);
	static const char disk_path[] = "/pci@f2000000/mac-io@c/ata-3@20000/disk@1";
	of_phandle root = of_dt_finddevice(ctx, "/");
	of_phandle chosen = of_dt_finddevice(ctx, "/chosen");
	of_phandle disk_ph = of_dt_finddevice(ctx, disk_path);
	CHECK(root != OF_INVALID_PHANDLE);
	CHECK(chosen != OF_INVALID_PHANDLE);
	CHECK(disk_ph != OF_INVALID_PHANDLE);

	/* Heap-allocated 64-byte mock guest RAM so ASan traps any 1-byte overrun. */
	uint8_t *ram = (uint8_t *)malloc(64);
	CHECK(ram != NULL);
	memset(ram, 0xCC, 64);
	of_ci_set_guest_ram_bounds(ctx, ram, 64);

	int rc;

	/* 1. getprop / getproplen / helpers with NULL name on a valid phandle. */
	if (!only || !strcmp(only, "null-name")) {
		memset(ram, 0xA5, 64);
		CHECK(ci(ctx, "getprop", 4, 1, root, 0, P(ram), 64, &rc) == (of_cell)-1
		      && rc == OF_CI_OK);
		for (int i = 0; i < 64; i++) CHECK(ram[i] == 0xA5);
		CHECK(ci(ctx, "getproplen", 2, 1, root, 0, 0, 0, &rc) == (of_cell)-1
		      && rc == OF_CI_OK);
		CHECK(ci(ctx, "setprop", 4, 1, chosen, 0, P(ram), 4, &rc) == (of_cell)-1
		      && rc == OF_CI_OK);
		CHECK(of_dt_getproplen(ctx, root, NULL) == -1);
		CHECK(of_dt_prop_is_nonfinal(ctx, root, NULL) == false);
		/* Positive controls: valid name still resolves. */
		of_cell mlen = ci(ctx, "getproplen", 2, 1, root, P("model"), 0, 0, &rc);
		CHECK(rc == OF_CI_OK && mlen > 0 && mlen <= 64);
		CHECK(ci(ctx, "getprop", 4, 1, root, P("model"), P(ram), mlen, &rc) == mlen
		      && rc == OF_CI_OK);
	}

	/* 2. read length bounded against guest RAM end under NS_M18_DISK_SERVE. */
	if (!only || !strcmp(only, "read-bounds")) {
		of_cell ih = ci(ctx, "open", 1, 1, P(disk_path), 0, 0, 0, &rc);
		CHECK(rc == OF_CI_OK && ih != OF_INVALID_IHANDLE);
		CHECK(ci(ctx, "seek", 3, 1, ih, 0, 100, 0, &rc) == 0 && rc == OF_CI_OK);

		/* Exact-fit positive control: 8 bytes at ram+56..ram+63. */
		memset(ram, 0xCC, 64);
		CHECK(ci(ctx, "read", 3, 1, ih, P(ram + 56), 8, 0, &rc) == 8 && rc == OF_CI_OK);
		CHECK(memcmp(ram + 56, bytes + 100, 8) == 0);   /* cursor now 108 */

		/* Out-of-bounds lengths and bad pointers: refused without writing or moving cursor. */
		memset(ram + 56, 0x5A, 8);
		const of_cell bad_lens[] = {
			9, 4096, 0x7fffffffU, 0x80000000U, 0xffffffffU,
			(of_cell)UINT64_C(0x100000004),
		};
		for (of_cell blen : bad_lens) {
			CHECK(ci(ctx, "read", 3, 1, ih, P(ram + 56), blen, 0, &rc) == (of_cell)-1
			      && rc == OF_CI_OK);
			for (int i = 56; i < 64; i++) CHECK(ram[i] == 0x5A);
		}
		CHECK(ci(ctx, "read", 3, 1, ih, 0, 8, 0, &rc) == (of_cell)-1 && rc == OF_CI_OK);

		uint8_t outside[16];
		memset(outside, 0x3C, sizeof(outside));
		CHECK(ci(ctx, "read", 3, 1, ih, P(outside), 4, 0, &rc) == (of_cell)-1
		      && rc == OF_CI_OK);
		for (uint8_t c : outside) CHECK(c == 0x3C);

		/* Cursor stayed at 108. */
		CHECK(ci(ctx, "read", 3, 1, ih, P(ram), 4, 0, &rc) == 4 && rc == OF_CI_OK);
		CHECK(memcmp(ram, bytes + 108, 4) == 0);
		CHECK(ci(ctx, "close", 1, 1, ih, 0, 0, 0, &rc) == 0 && rc == OF_CI_OK);
	}

	/* 3. setprop bounds + OOM handling + getprop/path/nextprop RAM-end bounds. */
	if (!only || !strcmp(only, "setprop-and-writers")) {
		/* setprop positive control */
		static const uint8_t payload[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
		memcpy(ram + 56, payload, sizeof(payload));
		CHECK(ci(ctx, "setprop", 4, 1, chosen, P("ns-ok"), P(ram + 56), 8, &rc) == 8
		      && rc == OF_CI_OK);
		memset(ram, 0, 16);
		CHECK(ci(ctx, "getprop", 4, 1, chosen, P("ns-ok"), P(ram), 8, &rc) == 8
		      && rc == OF_CI_OK);
		CHECK(memcmp(ram, payload, 8) == 0);

		/* setprop OOB / invalid lengths / invalid names */
		const of_cell bad_set_lens[] = {
			9, 4096, 0x7fffffffU, 0x80000000U, 0xffffffffU,
			(of_cell)OF_CI_MAX_PROP_LEN + 1,
		};
		for (of_cell blen : bad_set_lens) {
			CHECK(ci(ctx, "setprop", 4, 1, chosen, P("ns-bad"), P(ram + 56), blen, &rc)
			      == (of_cell)-1 && rc == OF_CI_OK);
			CHECK(of_dt_getproplen(ctx, chosen, "ns-bad") == -1);
		}
		CHECK(ci(ctx, "setprop", 4, 1, chosen, P("ns-nullsrc"), 0, 4, &rc)
		      == (of_cell)-1 && rc == OF_CI_OK);
		CHECK(ci(ctx, "setprop", 4, 1, chosen, P(""), P(ram), 4, &rc)
		      == (of_cell)-1 && rc == OF_CI_OK);
		char long_name[OF_CI_MAX_PROP_NAME + 2];
		memset(long_name, 'a', OF_CI_MAX_PROP_NAME + 1);
		long_name[OF_CI_MAX_PROP_NAME + 1] = '\0';
		CHECK(ci(ctx, "setprop", 4, 1, chosen, P(long_name), P(ram), 4, &rc)
		      == (of_cell)-1 && rc == OF_CI_OK);
		/* Cap OF_CI_MAX_PROP_LEN enforced even when RAM bounds are wide/unset. */
		of_ci_context *unbounded = of_ci_create_core99();
		of_phandle uch = of_dt_finddevice(unbounded, "/chosen");
		CHECK(ci(unbounded, "setprop", 4, 1, uch, P("ns-huge"), P(ram),
		         (of_cell)OF_CI_MAX_PROP_LEN + 1, &rc) == (of_cell)-1 && rc == OF_CI_OK);
		of_ci_destroy(unbounded);

		/* setprop OOM paths: existing property preserved, new property absent, no leaks. */
		uint8_t alt[8] = { 9, 9, 9, 9, 9, 9, 9, 9 };
		memcpy(ram, alt, 8);
		of_ci_test_fail_next_setprop_alloc(1);
		CHECK(ci(ctx, "setprop", 4, 1, chosen, P("ns-ok"), P(ram), 8, &rc)
		      == (of_cell)-1 && rc == OF_CI_OK);
		memset(ram, 0, 16);
		CHECK(ci(ctx, "getprop", 4, 1, chosen, P("ns-ok"), P(ram), 8, &rc) == 8);
		CHECK(memcmp(ram, payload, 8) == 0);

		of_ci_test_fail_next_setprop_alloc(2);
		CHECK(ci(ctx, "setprop", 4, 1, chosen, P("ns-oom2"), P(ram), 4, &rc)
		      == (of_cell)-1 && rc == OF_CI_OK);
		CHECK(of_dt_getproplen(ctx, chosen, "ns-oom2") == -1);

		of_ci_test_fail_next_setprop_alloc(3);
		CHECK(ci(ctx, "setprop", 4, 1, chosen, P("ns-oom3"), P(ram), 4, &rc)
		      == (of_cell)-1 && rc == OF_CI_OK);
		CHECK(of_dt_getproplen(ctx, chosen, "ns-oom3") == -1);

		/* getprop writer RAM-end bounds */
		memset(ram + 60, 0xE1, 4);
		CHECK(ci(ctx, "getprop", 4, 1, chosen, P("ns-ok"), P(ram + 60), 8, &rc)
		      == (of_cell)-1 && rc == OF_CI_OK);
		for (int i = 60; i < 64; i++) CHECK(ram[i] == 0xE1);
		CHECK(ci(ctx, "getprop", 4, 1, chosen, P("ns-ok"), P(ram + 60), 0xffffffffU, &rc)
		      == (of_cell)-1 && rc == OF_CI_OK);
		for (int i = 60; i < 64; i++) CHECK(ram[i] == 0xE1);
		/* Exact-fit truncated copy succeeds (returns real prop len 8, writes 4 bytes). */
		CHECK(ci(ctx, "getprop", 4, 1, chosen, P("ns-ok"), P(ram + 60), 4, &rc) == 8
		      && rc == OF_CI_OK);
		CHECK(memcmp(ram + 60, payload, 4) == 0);

		/* package-to-path, instance-to-path, canon writer RAM-end bounds */
		of_cell ih = ci(ctx, "open", 1, 1, P(disk_path), 0, 0, 0, &rc);
		CHECK(rc == OF_CI_OK && ih != OF_INVALID_IHANDLE);
		memset(ram + 56, 0xD2, 8);
		CHECK(ci(ctx, "package-to-path", 3, 1, disk_ph, P(ram + 56), 64, 0, &rc) == 0
		      && rc == OF_CI_OK);
		CHECK(ci(ctx, "package-to-path", 3, 1, disk_ph, P(ram + 56), 9, 0, &rc) == 0
		      && rc == OF_CI_OK);
		CHECK(ci(ctx, "package-to-path", 3, 1, disk_ph, P(ram + 56), 0xffffffffU, 0, &rc) == 0
		      && rc == OF_CI_OK);
		CHECK(ci(ctx, "instance-to-path", 3, 1, ih, P(ram + 56), 64, 0, &rc) == 0
		      && rc == OF_CI_OK);
		CHECK(ci(ctx, "canon", 3, 1, P("/chosen"), P(ram + 56), 64, 0, &rc) == 0
		      && rc == OF_CI_OK);
		for (int i = 56; i < 64; i++) CHECK(ram[i] == 0xD2);
		/* Exact-fit positive controls: "/chosen" is 7 bytes + NUL = 8 bytes. */
		CHECK(ci(ctx, "package-to-path", 3, 1, chosen, P(ram + 56), 8, 0, &rc) == 7
		      && rc == OF_CI_OK);
		CHECK(memcmp(ram + 56, "/chosen", 8) == 0);
		memset(ram + 56, 0xD2, 8);
		CHECK(ci(ctx, "canon", 3, 1, P("/chosen"), P(ram + 56), 8, 0, &rc) == 7
		      && rc == OF_CI_OK);
		CHECK(memcmp(ram + 56, "/chosen", 8) == 0);
		CHECK(ci(ctx, "close", 1, 1, ih, 0, 0, 0, &rc) == 0 && rc == OF_CI_OK);

		/* nextprop writer RAM-end bounds */
		memset(ram + 60, 0xB3, 4);
		CHECK(ci(ctx, "nextprop", 3, 1, chosen, 0, P(ram + 60), 0, &rc) == (of_cell)-1
		      && rc == OF_CI_OK);
		for (int i = 60; i < 64; i++) CHECK(ram[i] == 0xB3);
		char out_np[32];
		memset(out_np, 0xB4, sizeof(out_np));
		CHECK(ci(ctx, "nextprop", 3, 1, chosen, 0, P(out_np), 0, &rc) == (of_cell)-1
		      && rc == OF_CI_OK);
		for (char c : out_np) CHECK((unsigned char)c == 0xB4);
		memset(ram, 0, 64);
		CHECK(ci(ctx, "nextprop", 3, 1, chosen, 0, P(ram), 0, &rc) == 1 && rc == OF_CI_OK);
		CHECK(ram[0] != '\0');
	}

	/* 4. Unbounded / negative n_args and n_rets rejected before indexing. */
	if (!only || !strcmp(only, "counts")) {
		of_ci_context *c_cnt = of_ci_create_core99();
		struct { of_cell na; of_cell nr; } bad_counts[] = {
			{ 0xfffffff0U, 1 },
			{ 0xffffffffU, 1 },
			{ 1, 0xffffffffU },
			{ 30, 0 },
			{ 20, 10 },
			{ 0, 30 },
			{ UINT64_C(0x100000001), 1 },
			{ 1, UINT64_C(0x100000001) },
		};
		unsigned expected_unres = 0;
		for (const auto &bc : bad_counts) {
			struct {
				of_cell before[4];
				of_cell arr[4];
				of_cell after[4];
			} guarded;
			for (int i = 0; i < 4; i++) {
				guarded.before[i] = UINT64_C(0xCAFEBABE11223344);
				guarded.after[i]  = UINT64_C(0xDEADC0DE55667788);
			}
			guarded.arr[0] = P("finddevice");
			guarded.arr[1] = bc.na;
			guarded.arr[2] = bc.nr;
			guarded.arr[3] = UINT64_C(0x123456789ABCDEF0);
			CHECK(of_ci_callback(c_cnt, guarded.arr) == OF_CI_FAIL);
			expected_unres++;
			CHECK(of_ci_unresolved_count(c_cnt) == expected_unres);
			for (int i = 0; i < 4; i++) {
				CHECK(guarded.before[i] == UINT64_C(0xCAFEBABE11223344));
				CHECK(guarded.after[i]  == UINT64_C(0xDEADC0DE55667788));
			}
			CHECK(guarded.arr[3] == UINT64_C(0x123456789ABCDEF0));
		}
		/* Heap-allocated minimal 4-cell frame with n_args=0, n_rets=1 must not over-read. */
		of_cell *tiny = (of_cell *)malloc(4 * sizeof(of_cell));
		CHECK(tiny != NULL);
		const char *svcs[] = {
			"finddevice", "getprop", "setprop", "getproplen", "nextprop",
			"open", "close", "instance-to-package", "package-to-path",
			"instance-to-path", "canon", "seek", "read", "claim",
		};
		for (const char *s : svcs) {
			tiny[0] = P(s); tiny[1] = 0; tiny[2] = 1; tiny[3] = 0;
			CHECK(of_ci_callback(c_cnt, tiny) == OF_CI_OK);
		}
		free(tiny);
		of_ci_destroy(c_cnt);
	}

	/* 5. Legacy close tombstones handle and ihandle_open reclaims closed slots. */
	if (!only || !strcmp(only, "close-reuse")) {
		of_ci_context *c_cl = of_ci_create_core99();
		of_ci_set_guest_ram_bounds(c_cl, ram, 64);
		of_phandle c_disk = of_dt_finddevice(c_cl, disk_path);
		of_phandle c_chosen = of_dt_finddevice(c_cl, "/chosen");
		CHECK(c_disk != OF_INVALID_PHANDLE && c_chosen != OF_INVALID_PHANDLE);

		of_cell h_live = ci(c_cl, "open", 1, 1, P(disk_path), 0, 0, 0, &rc);
		of_cell h1 = ci(c_cl, "open", 1, 1, P("/chosen"), 0, 0, 0, &rc);
		CHECK(rc == OF_CI_OK && h_live != OF_INVALID_IHANDLE && h1 != OF_INVALID_IHANDLE);
		CHECK(ci(c_cl, "seek", 3, 1, h_live, 0, 200, 0, &rc) == 0);
		CHECK(ci(c_cl, "instance-to-package", 1, 1, h1, 0, 0, 0, &rc) == c_chosen);
		CHECK(of_ci_ihandle_is_node(c_cl, (of_ihandle)h1, "chosen"));

		/* Close tombstones h1 immediately. */
		CHECK(ci(c_cl, "close", 1, 1, h1, 0, 0, 0, &rc) == 0 && rc == OF_CI_OK);
		CHECK(ci(c_cl, "instance-to-package", 1, 1, h1, 0, 0, 0, &rc) == OF_INVALID_PHANDLE);
		CHECK(!of_ci_ihandle_is_node(c_cl, (of_ihandle)h1, "chosen"));
		memset(ram, 0x77, 64);
		CHECK(ci(c_cl, "instance-to-path", 3, 1, h1, P(ram), 64, 0, &rc) == 0);
		CHECK(ram[0] == 0x77);
		CHECK(ci(c_cl, "read", 3, 1, h1, P(ram), 8, 0, &rc) == 0);
		CHECK(ram[0] == 0x77);

		/* Double-close and invalid handles are safe no-ops; h_live untouched. */
		const of_cell bad_close[] = {
			h1, 0, 65, 0xffffffffU, (of_cell)UINT64_C(0x100000000) | h_live,
		};
		for (of_cell bc : bad_close)
			CHECK(ci(c_cl, "close", 1, 1, bc, 0, 0, 0, &rc) == 0 && rc == OF_CI_OK);
		CHECK(ci(c_cl, "instance-to-package", 1, 1, h_live, 0, 0, 0, &rc) == c_disk);
		CHECK(ci(c_cl, "read", 3, 1, h_live, P(ram), 4, 0, &rc) == 4);
		CHECK(memcmp(ram, bytes + 200, 4) == 0);

		/* 100 sequential open+close cycles succeed past the 64-entry table limit,
		 * and each reclaimed handle starts with a fresh zero cursor. */
		for (int i = 0; i < 100; i++) {
			of_cell h = ci(c_cl, "open", 1, 1, P(disk_path), 0, 0, 0, &rc);
			CHECK(rc == OF_CI_OK && h != OF_INVALID_IHANDLE && h >= 1 && h <= 64);
			CHECK(ci(c_cl, "instance-to-package", 1, 1, h, 0, 0, 0, &rc) == c_disk);
			CHECK(ci(c_cl, "read", 3, 1, h, P(ram), 4, 0, &rc) == 4);
			CHECK(memcmp(ram, bytes, 4) == 0);
			CHECK(ci(c_cl, "seek", 3, 1, h, 0, 512, 0, &rc) == 0);
			CHECK(ci(c_cl, "close", 1, 1, h, 0, 0, 0, &rc) == 0);
			CHECK(ci(c_cl, "instance-to-package", 1, 1, h, 0, 0, 0, &rc)
			      == OF_INVALID_PHANDLE);
		}

		/* 64 simultaneous live handles still hit capacity; closing one frees that slot. */
		of_cell live[64];
		int n_live = 0;
		for (int i = 0; i < 64; i++) {
			of_cell h = ci(c_cl, "open", 1, 1, P("/chosen"), 0, 0, 0, &rc);
			if (h == OF_INVALID_IHANDLE) break;
			live[n_live++] = h;
		}
		CHECK(n_live > 0);
		CHECK(ci(c_cl, "open", 1, 1, P("/chosen"), 0, 0, 0, &rc) == OF_INVALID_IHANDLE);
		of_cell freed = live[n_live / 2];
		CHECK(ci(c_cl, "close", 1, 1, freed, 0, 0, 0, &rc) == 0);
		of_cell reclaimed = ci(c_cl, "open", 1, 1, P(disk_path), 0, 0, 0, &rc);
		CHECK(reclaimed == freed);
		CHECK(ci(c_cl, "instance-to-package", 1, 1, reclaimed, 0, 0, 0, &rc) == c_disk);

		of_ci_destroy(c_cl);
	}

	free(ram);
	of_ci_destroy(ctx);
	unlink(media);
}

static void check_cpu_node_for_pvr(uint32 test_pvr, const char *want_path,
                                   const char *absent_path, const char *want_name)
{
	PVR = test_pvr;
	of_ci_context *ctx = of_ci_create_core99();
	CHECK(ctx != NULL);

	of_phandle cpu = of_dt_finddevice(ctx, want_path);
	CHECK(cpu != OF_INVALID_PHANDLE);
	CHECK(of_dt_finddevice(ctx, absent_path) == OF_INVALID_PHANDLE);
	CHECK(of_dt_finddevice(ctx, "/cpus/@0") == cpu);
	CHECK(of_dt_finddevice(ctx, "/cpus/@0/l2-cache") != OF_INVALID_PHANDLE);

	char name[32];
	memset(name, 0, sizeof(name));
	int rc = 0;
	of_cell nlen = ci(ctx, "getprop", 4, 1, cpu, P("name"), P(name), sizeof(name), &rc);
	CHECK(rc == OF_CI_OK);
	CHECK((int64_t)nlen == (int)strlen(want_name) + 1);
	CHECK(strcmp(name, want_name) == 0);

	unsigned char ver[4];
	memset(ver, 0, sizeof(ver));
	of_cell vlen = ci(ctx, "getprop", 4, 1, cpu, P("cpu-version"), P(ver), sizeof(ver), &rc);
	CHECK(rc == OF_CI_OK && (int64_t)vlen == 4);
	CHECK(get_be32(ver) == test_pvr);

	of_ci_destroy(ctx);
}

static void check_cpu_model(void)
{
	const uint32 saved_pvr = PVR;
	check_cpu_node_for_pvr(0x000c0000u, "/cpus/PowerPC,G4@0",
	                       "/cpus/PowerPC,750@0", "PowerPC,G4");
	check_cpu_node_for_pvr(0x00080000u, "/cpus/PowerPC,750@0",
	                       "/cpus/PowerPC,G4@0", "PowerPC,750");
	PVR = saved_pvr;
}

static void check_powerbook_topology(void)
{
	CHECK(setenv("NS_M18_OFCI_ADB", "1", 1) == 0);
	of_ci_context *pb = of_ci_create_core99_for_form(true, false, false);
	CHECK(pb != NULL);

	of_phandle root = of_dt_finddevice(pb, "/");
	CHECK(root != OF_INVALID_PHANDLE);
	char buf[128];
	int rc = -1;
	memset(buf, 0, sizeof(buf));
	ci(pb, "getprop", 4, 1, root, P("model"), P(buf), sizeof(buf), &rc);
	CHECK(rc == OF_CI_OK && strcmp(buf, "PowerBook3,2") == 0);

	CHECK(of_dt_finddevice(pb, "/pci/mac-io/via-pmu") != OF_INVALID_PHANDLE);
	CHECK(of_dt_finddevice(pb, "/pci/mac-io/via-cuda") == OF_INVALID_PHANDLE);

	of_phandle pmgt = of_dt_finddevice(pb, "/pci/mac-io/via-pmu/power-mgt");
	CHECK(pmgt != OF_INVALID_PHANDLE);
	memset(buf, 0, sizeof(buf));
	ci(pb, "getprop", 4, 1, pmgt, P("compatible"), P(buf), sizeof(buf), &rc);
	CHECK(rc == OF_CI_OK && strcmp(buf, "via-pmu-99") == 0);
	memset(buf, 0, sizeof(buf));
	ci(pb, "getprop", 4, 1, pmgt, P("registry-name"), P(buf), sizeof(buf), &rc);
	CHECK(rc == OF_CI_OK && strcmp(buf, "extint-gpio1") == 0);
	CHECK(of_dt_getproplen(pb, pmgt, "prim-info") > 0);

	CHECK(of_dt_finddevice(pb, "/pci/mac-io/via-pmu/rtc") != OF_INVALID_PHANDLE);

	of_phandle gpio1 = of_dt_finddevice(pb, "/pci/mac-io/gpio/extint-gpio1");
	CHECK(gpio1 != OF_INVALID_PHANDLE);
	unsigned char irq[8];
	memset(irq, 0, sizeof(irq));
	of_cell irql = ci(pb, "getprop", 4, 1, gpio1, P("interrupts"), P(irq), sizeof(irq), &rc);
	CHECK(rc == OF_CI_OK && (int64_t)irql == 8);
	CHECK(get_be32(irq) == 0x2Fu);

	CHECK(of_dt_finddevice(pb, "/pci/mac-io/battery") != OF_INVALID_PHANDLE);
	CHECK(of_dt_finddevice(pb, "/pci/mac-io/backlight") != OF_INVALID_PHANDLE);

	of_phandle kbd = of_dt_finddevice(pb, "/pci/mac-io/via-pmu/adb/keyboard");
	CHECK(kbd != OF_INVALID_PHANDLE);
	CHECK(of_dt_getproplen(pb, kbd, "AAPL,has-embedded-fn-keys") == 4);
	of_ci_destroy(pb);
}

int main(int argc, char **argv)
{
	/* This standalone fixture intentionally exercises the historically
	 * default-on OF-CI rows while retaining its paravirtual-safe process default
	 * for unrelated profile-aware topology (display/ADB).  Pin the reviewed rows
	 * explicitly now that their production defaults are profile-scoped. */
	static const char *const fixture_on[] = {
		"NS_M18_DEV_USB",
		"NS_M18_OFCI_AAPL_INTERRUPTS", "NS_M18_OFCI_CHOSEN_IHANDLES",
		"NS_M18_OFCI_COMPAT", "NS_M18_OFCI_CPU_PROPS",
		"NS_M18_OFCI_IC_CELLS2", "NS_M18_OFCI_IC_PHANDLE",
		"NS_M18_OFCI_INTERRUPTS", "NS_M18_OFCI_MACHINE_ID",
		"NS_M18_OFCI_MACIO_CELLS",
	};
	for (size_t i = 0; i < sizeof(fixture_on) / sizeof(fixture_on[0]); i++)
		CHECK(setenv(fixture_on[i], "1", 1) == 0);
	if (argc == 2 && strcmp(argv[1], "--gmac") == 0) {
		check_gmac_topology();
		printf("test_openfirmware_ci: GMAC topology: PASS (%d checks)\n", n_pass);
		return 0;
	}
	if (argc == 2 && strcmp(argv[1], "--escc-topology") == 0) {
		check_escc_topology();
		printf("test_openfirmware_ci: ESCC topology: PASS (%d checks)\n", n_pass);
		return 0;
	}
	if (argc == 2 && strcmp(argv[1], "--disk-bootdev") == 0) {
		check_disk_bootdev_topology();
		printf("test_openfirmware_ci: disk boot topology: PASS (%d checks)\n", n_pass);
		return 0;
	}
	if (argc == 2 && strcmp(argv[1], "--nvram-boot-device") == 0) {
		check_nvram_boot_device();
		printf("test_openfirmware_ci: NVRAM boot-device translation: PASS (%d checks)\n", n_pass);
		return 0;
	}
	if (argc == 2 && strcmp(argv[1], "--display-device") == 0) {
		check_display_device_topology(true);
		printf("test_openfirmware_ci: display device topology: PASS (%d checks)\n", n_pass);
		return 0;
	}
	if (argc == 2 && strcmp(argv[1], "--display-device-pic-cells1") == 0) {
		check_display_device_topology(false);
		printf("test_openfirmware_ci: display device one-cell PIC topology: "
		       "PASS (%d checks)\n", n_pass);
		return 0;
	}
	if (argc == 2 && strcmp(argv[1], "--ati-display-probe") == 0) {
		check_ati_display_probe_topology();
		printf("test_openfirmware_ci: ATI display probe topology: "
		       "PASS (%d checks)\n", n_pass);
		return 0;
	}
	if (argc == 2 && strcmp(argv[1], "--ati-agp-topology") == 0) {
		check_ati_agp_topology();
		printf("test_openfirmware_ci: ATI AGP topology: PASS (%d checks)\n",
		       n_pass);
		return 0;
	}
	if (argc == 2 && strcmp(argv[1], "--cpu-model") == 0) {
		check_cpu_model();
		printf("test_openfirmware_ci: CPU model /cpus node: PASS (%d checks)\n",
		       n_pass);
		return 0;
	}
	if (argc == 2 && strcmp(argv[1], "--powerbook") == 0) {
		check_powerbook_topology();
		printf("test_openfirmware_ci: PowerBook3,2 topology: PASS (%d checks)\n",
		       n_pass);
		return 0;
	}
	if (argc >= 2 && argc <= 3 && strcmp(argv[1], "--bad-ihandles") == 0) {
		check_bad_ihandles(argc == 3 ? argv[2] : NULL);
		printf("test_openfirmware_ci: bad instance handles%s%s: PASS (%d checks)\n",
		       argc == 3 ? " " : "", argc == 3 ? argv[2] : "", n_pass);
		return 0;
	}
	if (argc >= 2 && argc <= 3 && strcmp(argv[1], "--bounds") == 0) {
		check_bounds(argc == 3 ? argv[2] : NULL);
		printf("test_openfirmware_ci: guest bounds%s%s: PASS (%d checks)\n",
		       argc == 3 ? " " : "", argc == 3 ? argv[2] : "", n_pass);
		return 0;
	}
	CHECK(argc == 1);
	of_ci_context *ctx = of_ci_create_core99();
	/* #2670: gate off (default) keeps the root placeholder and no GMAC function. */
	CHECK(of_dt_finddevice(ctx, "/ethernet") != OF_INVALID_PHANDLE);
	CHECK(of_dt_finddevice(ctx, "/pci@f2000000/ethernet@d") == OF_INVALID_PHANDLE);
	{
		of_phandle usb = of_dt_finddevice(ctx, "/pci@f2000000/usb@1a");
		static const unsigned char compatible[] =
			"pci106b,3f\0pciclass,0c0310";
		static const uint32_t assigned[5] =
			{0x8200d010u, 0, 0xF3030000u, 0, 0x1000u};
		unsigned char buf[64];
		int rc;
		CHECK(usb != OF_INVALID_PHANDLE);
		of_cell len = ci(ctx, "getprop", 4, 1, usb, P("compatible"),
		                 P(buf), sizeof(buf), &rc);
		CHECK(rc == OF_CI_OK && len == sizeof(compatible));
		CHECK(memcmp(buf, compatible, sizeof(compatible)) == 0);
		CHECK(of_dt_getproplen(ctx, usb, "assigned-addresses") == 20);
		len = ci(ctx, "getprop", 4, 1, usb, P("assigned-addresses"),
		         P(buf), sizeof(buf), &rc);
		CHECK(rc == OF_CI_OK && len == 20);
		for (unsigned i = 0; i < 5; i++)
			CHECK(get_be32(buf + i * 4) == assigned[i]);
		len = ci(ctx, "getprop", 4, 1, usb, P("vendor-id"),
		         P(buf), sizeof(buf), &rc);
		CHECK(rc == OF_CI_OK && len == 4 && get_be32(buf) == 0x106b);
		len = ci(ctx, "getprop", 4, 1, usb, P("device-id"),
		         P(buf), sizeof(buf), &rc);
		CHECK(rc == OF_CI_OK && len == 4 && get_be32(buf) == 0x003f);
		len = ci(ctx, "getprop", 4, 1, usb, P("class-code"),
		         P(buf), sizeof(buf), &rc);
		CHECK(rc == OF_CI_OK && len == 4 && get_be32(buf) == 0x000c0310);
		CHECK(of_dt_finddevice(ctx, "/pci/mac-io/usb") == OF_INVALID_PHANDLE);
	}

	const int N_DIRECT = (int)(sizeof(FIX_DIRECT_SERVICES) / sizeof(char *));
	const int N_METHOD = (int)(sizeof(FIX_CALL_METHODS) / sizeof(char *));
	const int N_LIT    = (int)(sizeof(FIX_INTERPRET_LITERALS) / sizeof(char *));

	/* Fixture provenance guard: the committed battery is the recon's 21/14/3. */
	CHECK(N_DIRECT == 21);
	CHECK(N_METHOD == 14);
	CHECK(N_LIT == 3);

	/* =================================================================
	 * A. Dispatch resolution — G2a.b: unresolved == 0 across 21 + 14 + 3.
	 *    Driven from the COMMITTED fixture (P-M1), not the dispatch table.
	 * ================================================================= */

	/* (a) 21 direct services with a representative arg set each. */
	for (int i = 0; i < N_DIRECT; i++) {
		int rc;
		ci(ctx, FIX_DIRECT_SERVICES[i], 4, 1, 0, 0, 0, 0, &rc);
		CHECK(rc == OF_CI_OK);
	}
	CHECK(of_ci_unresolved_count(ctx) == 0);

	/* (b) 14 call-method names against an opened ihandle + injected double. */
	for (int i = 0; i < N_METHOD; i++)
		CHECK(of_ci_register_method(ctx, FIX_CALL_METHODS[i], cm_double, NULL));

	/* open an instance to call against */
	int orc;
	of_cell ih = ci(ctx, "open", 1, 1,
	                P("/pci/mac-io/via-cuda"), 0, 0, 0, &orc);
	CHECK(orc == OF_CI_OK);
	CHECK(ih != OF_INVALID_IHANDLE);

	for (int i = 0; i < N_METHOD; i++) {
		of_cell arr[OF_CI_MAX_CELLS];
		memset(arr, 0, sizeof(arr));
		/* call-method <name> <ihandle> <in0> <in1> ; n_rets=2 */
		arr[0] = P("call-method");
		arr[1] = 4;                /* method, ihandle, in0, in1 */
		arr[2] = 2;                /* catch-result + 1 return */
		arr[3] = P(FIX_CALL_METHODS[i]);
		arr[4] = ih;
		arr[5] = 0x1000 + i;       /* decoded in0 (e.g. block#) */
		arr[6] = 0x40 + i;         /* decoded in1 (e.g. count)  */
		cm_invocations = 0;
		int rc = of_ci_callback(ctx, arr);
		CHECK(rc == OF_CI_OK);
		/* the double observed the DECODED args (P-M1 substance) */
		CHECK(cm_invocations == 1);
		CHECK(strcmp(cm_last_method, FIX_CALL_METHODS[i]) == 0);
		CHECK(cm_last_ihandle == (of_ihandle)ih);
		CHECK(cm_last_n_in == 2);
		CHECK(cm_last_in[0] == (of_cell)(0x1000 + i));
		CHECK(cm_last_in[1] == (of_cell)(0x40 + i));
		CHECK(arr[7] == 0);        /* rets[0] catch-result */
		CHECK(arr[8] == 0xC0FFEE); /* rets[1] method return */
	}
	CHECK(of_ci_unresolved_count(ctx) == 0);

	/* (c) 3 interpret literals. */
	for (int i = 0; i < N_LIT; i++) {
		int rc;
		ci(ctx, "interpret", 1, 1, P(FIX_INTERPRET_LITERALS[i]), 0, 0, 0, &rc);
		CHECK(rc == OF_CI_OK);
	}
	CHECK(of_ci_unresolved_count(ctx) == 0);

	/* Negative controls: an unknown service / method / literal MUST be
	 * counted UNRESOLVED (proves the gate is not vacuous). */
	{
		int rc;
		ci(ctx, "no-such-service", 0, 1, 0, 0, 0, 0, &rc);
		CHECK(rc == OF_CI_FAIL);
		CHECK(of_ci_unresolved_count(ctx) == 1);

		of_cell arr[OF_CI_MAX_CELLS];
		memset(arr, 0, sizeof(arr));
		arr[0] = P("call-method"); arr[1] = 2; arr[2] = 1;
		arr[3] = P("no-such-method"); arr[4] = ih;
		CHECK(of_ci_callback(ctx, arr) == OF_CI_FAIL);
		CHECK(of_ci_unresolved_count(ctx) == 2);

		ci(ctx, "interpret", 1, 1, P("frobnicate"), 0, 0, 0, &rc);
		CHECK(rc == OF_CI_FAIL);
		CHECK(of_ci_unresolved_count(ctx) == 3);
	}

	/* Fresh context for the coverage half so the negative-control unresolved
	 * count doesn't bleed into G2a.c's assertions. */
	of_ci_destroy(ctx);
	ctx = of_ci_create_core99();

	/* =================================================================
	 * B. DT coverage — G2a.c: every finddevice / getprop / nextprop in the
	 *    OpenBIOS-observed set is answered. (Honest: answers-the-observed-set,
	 *    NOT real-Core99-proven.)
	 * ================================================================= */

	/* finddevice: every SHORT static spelling resolves (ADV-1 component-wise). */
	for (int i = 0; i < (int)(sizeof(FIX_FINDDEVICE_PATHS)/sizeof(char*)); i++) {
		int rc;
		of_cell ph = ci(ctx, "finddevice", 1, 1,
		                P(FIX_FINDDEVICE_PATHS[i]), 0, 0, 0, &rc);
		CHECK(rc == OF_CI_OK);
		CHECK((int64_t)ph != -1);            /* resolved, not a miss */
		CHECK((of_phandle)ph != OF_INVALID_PHANDLE);
	}

	/* ADV-1 substance: the short spelling resolves to the SAME node as the
	 * fully-qualified canonical unit-address form (component-wise match, NOT
	 * exact-string + alias lookup). */
	{
		of_phandle a = of_dt_finddevice(ctx, "/pci/mac-io/interrupt-controller");
		of_phandle b = of_dt_finddevice(ctx,
			"/pci@f2000000/mac-io@c/interrupt-controller@40000");
		CHECK(a != OF_INVALID_PHANDLE);
		CHECK(a == b);
		/* a unit-address-only component (/cpus/@0) resolves the cpu node */
		CHECK(of_dt_finddevice(ctx, "/cpus/@0") != OF_INVALID_PHANDLE);
		/* a genuinely-absent path is a clean miss (service still resolves) */
		int rc;
		of_cell miss = ci(ctx, "finddevice", 1, 1, P("/nonexistent"), 0,0,0,&rc);
		CHECK(rc == OF_CI_OK);
		CHECK((int64_t)miss == -1);
	}

	/* getprop coverage: every (path, prop) pair is answered (len >= 0). */
	for (int i = 0; i < (int)(sizeof(FIX_GETPROP)/sizeof(FIX_GETPROP[0])); i++) {
		of_phandle ph = of_dt_finddevice(ctx, FIX_GETPROP[i].path);
		CHECK(ph != OF_INVALID_PHANDLE);
		char buf[256];
		int rc;
		of_cell len = ci(ctx, "getprop", 4, 1,
		                 ph, P(FIX_GETPROP[i].prop), P(buf), sizeof(buf), &rc);
		CHECK(rc == OF_CI_OK);
		CHECK((int64_t)len >= 0);
		/* getproplen agrees */
		CHECK(of_dt_getproplen(ctx, ph, FIX_GETPROP[i].prop) == (int)(int64_t)len);
	}

	/* The direct-ELF launch must reproduce the exact container BootScript's
	 * toolbox property spelling: v02.13 uses image,lzss; later ROMs use parcels.
	 * Never expose both keys, and preserve the two-cell BE value while renaming. */
	{
		of_phandle macos = of_dt_finddevice(ctx, "/rom/macos");
		CHECK(macos != OF_INVALID_PHANDLE);
		CHECK(of_ci_set_toolbox_payload(ctx, true, 0x00c00000u, 0x0023a354u));
		CHECK(of_dt_getproplen(ctx, macos, "AAPL,toolbox-parcels") == -1);
		CHECK(of_dt_getproplen(ctx, macos, "AAPL,toolbox-image,lzss") == 8);
		unsigned char value[8] = {0}; int rc;
		of_cell len = ci(ctx, "getprop", 4, 1, macos,
		                 P("AAPL,toolbox-image,lzss"), P(value), sizeof value, &rc);
		const unsigned char expected[8] = {0x00,0xc0,0x00,0x00, 0x00,0x23,0xa3,0x54};
		CHECK(rc == OF_CI_OK && (int64_t)len == 8);
		CHECK(memcmp(value, expected, sizeof expected) == 0);
		CHECK(of_ci_set_toolbox_payload(ctx, false, 0x00c00000u, 0x00259c8cu));
		CHECK(of_dt_getproplen(ctx, macos, "AAPL,toolbox-image,lzss") == -1);
		CHECK(of_dt_getproplen(ctx, macos, "AAPL,toolbox-parcels") == 8);
		CHECK(!of_ci_set_toolbox_payload(NULL, false, 0, 0));
	}

	/* A couple of pinned VALUE spot-checks (mutation-resistant, NOT echoes). */
	{
		of_phandle macio = of_dt_finddevice(ctx, "/pci/mac-io");
		char buf[64];
		int rc;
		of_cell len = ci(ctx, "getprop", 4, 1,
		                 macio, P("device_type"), P(buf), sizeof(buf), &rc);
		CHECK(rc == OF_CI_OK);
		CHECK(strcmp(buf, "mac-io") == 0);
		CHECK((int64_t)len == (int)strlen("mac-io") + 1);
		of_phandle pic = of_dt_finddevice(ctx, "/pci/mac-io/interrupt-controller");
		ci(ctx, "getprop", 4, 1, pic, P("device_type"), P(buf), sizeof(buf), &rc);
		CHECK(strcmp(buf, "open-pic") == 0);
	}

	/* Real PowerBook6,4 UniNorth host aperture: two big-endian cells
	 * <0xf2000000 0x02000000>. */
	{
		static const unsigned char expected_reg[8] = {
			0xF2, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00
		};
		of_phandle pci = of_dt_finddevice(ctx, "/pci@f2000000");
		CHECK(pci != OF_INVALID_PHANDLE);
		unsigned char buf[8]; memset(buf, 0, sizeof(buf));
		int rc;
		of_cell len = ci(ctx, "getprop", 4, 1,
		                 pci, P("reg"), P(buf), sizeof(buf), &rc);
		CHECK(rc == OF_CI_OK);
		CHECK((int64_t)len == (int)sizeof(expected_reg));
		CHECK(memcmp(buf, expected_reg, sizeof(expected_reg)) == 0);
	}

	/* P-M2 carve-out: interrupt-map / -mask resolve + getproplen NON-FINAL;
	 * the tuple cell content is NEVER asserted. */
	{
		of_phandle pic = of_dt_finddevice(ctx, "/pci/mac-io/interrupt-controller");
		CHECK(pic != OF_INVALID_PHANDLE);
		int rc;
		of_cell l1 = ci(ctx, "getproplen", 2, 1, pic, P("interrupt-map"), 0,0,&rc);
		CHECK(rc == OF_CI_OK);
		CHECK((int64_t)l1 >= 0);                                 /* query resolves */
		CHECK(of_dt_prop_is_nonfinal(ctx, pic, "interrupt-map"));/* marked NON-FINAL */
		of_cell l2 = ci(ctx, "getproplen", 2, 1, pic,
		                P("interrupt-map-mask"), 0, 0, &rc);
		CHECK(rc == OF_CI_OK);
		CHECK((int64_t)l2 >= 0);
		CHECK(of_dt_prop_is_nonfinal(ctx, pic, "interrupt-map-mask"));
		/* a FINAL property is NOT flagged non-final (the marker discriminates) */
		CHECK(!of_dt_prop_is_nonfinal(ctx, pic, "device_type"));
	}

	/* nextprop full-tree-walk (G2a.c runtime breadth, NOT static x1). */
	{
		of_phandle root = of_dt_finddevice(ctx, "/");
		CHECK(root != OF_INVALID_PHANDLE);
		int nodes = walk_node(ctx, root, 0);
		CHECK(nodes >= 18);   /* the full Core99 + scaffolding node set */
	}

	/* =================================================================
	 * C. S2a-impl adversary regression rows (each FAILS before its fix).
	 * ================================================================= */

	/* C1 — setprop must actually mutate (write-then-read-back). Before the fix
	 * setprop fell into the generic accept-else and reported success while
	 * storing nothing, so getprop returned stale/absent data. */
	{
		of_phandle macos = of_dt_finddevice(ctx, "/rom/macos");
		CHECK(macos != OF_INVALID_PHANDLE);
		/* (a) overwrite an EXISTING property and read the new value back */
		const unsigned char newval[4] = { 0xDE, 0xAD, 0xBE, 0xEF };
		int rc;
		of_cell wlen = ci(ctx, "setprop", 4, 1, macos,
		                  P("AAPL,toolbox-parcels"), P(newval), 4, &rc);
		CHECK(rc == OF_CI_OK);
		CHECK((int64_t)wlen == 4);            /* IEEE-1275 returns the new length */
		unsigned char rbuf[16]; memset(rbuf, 0, sizeof(rbuf));
		of_cell rlen = ci(ctx, "getprop", 4, 1, macos,
		                  P("AAPL,toolbox-parcels"), P(rbuf), sizeof(rbuf), &rc);
		CHECK(rc == OF_CI_OK);
		CHECK((int64_t)rlen == 4);
		CHECK(memcmp(rbuf, newval, 4) == 0);  /* the blind spot: read-back */
		/* (b) create a BRAND-NEW property name and read it back */
		const unsigned char rsv[8] = { 1,2,3,4,5,6,7,8 };
		CHECK(of_dt_getproplen(ctx, macos, "AAPL,reserved-memory-space") == -1);
		ci(ctx, "setprop", 4, 1, macos,
		   P("AAPL,reserved-memory-space"), P(rsv), 8, &rc);
		CHECK(rc == OF_CI_OK);
		CHECK(of_dt_getproplen(ctx, macos, "AAPL,reserved-memory-space") == 8);
		unsigned char rbuf2[16]; memset(rbuf2, 0, sizeof(rbuf2));
		ci(ctx, "getprop", 4, 1, macos,
		   P("AAPL,reserved-memory-space"), P(rbuf2), sizeof(rbuf2), &rc);
		CHECK(memcmp(rbuf2, rsv, 8) == 0);
	}

	/* C2 — finddevice must honor the query's @unit-address (ADV-1). Two
	 * same-name siblings (disk@0 / disk@1) under /scratch: the addressed query
	 * must resolve the RIGHT one (before the fix both resolved disk@0), the
	 * omit query resolves the first. */
	{
		of_phandle d0 = of_dt_finddevice(ctx, "/scratch/disk@0");
		of_phandle d1 = of_dt_finddevice(ctx, "/scratch/disk@1");
		of_phandle dom = of_dt_finddevice(ctx, "/scratch/disk");
		CHECK(d0 != OF_INVALID_PHANDLE);
		CHECK(d1 != OF_INVALID_PHANDLE);
		CHECK(d0 != d1);          /* the addressed queries resolve DISTINCT nodes */
		CHECK(dom == d0);         /* ADV-1: omit query resolves the first sibling */
	}

	/* C3 — nextprop returns -1 (invalid previous), not 0 (end), for an unknown
	 * non-empty `previous`. */
	{
		of_phandle macio = of_dt_finddevice(ctx, "/pci/mac-io");
		CHECK(macio != OF_INVALID_PHANDLE);
		char buf[64];
		int rc;
		of_cell r = ci(ctx, "nextprop", 3, 1,
		               macio, P("nonexistent-prop"), P(buf), 0, &rc);
		CHECK(rc == OF_CI_OK);
		CHECK((int64_t)r == -1);  /* invalid previous (was 0 before the fix) */
		/* the normal "" -> first walk still works */
		of_cell r0 = ci(ctx, "nextprop", 3, 1, macio, P(""), P(buf), 0, &rc);
		CHECK((int64_t)r0 == 1);
	}

	of_ci_destroy(ctx);
	check_cpu_model();

	/* PowerBook3,2 (via-pmu) Laptop OF profile check (ADB gated on env) */
	{
		of_ci_context *pb = of_ci_create_core99_for_form(true, false, false);
		CHECK(pb != NULL);
		of_phandle root = of_dt_finddevice(pb, "/");
		CHECK(root != OF_INVALID_PHANDLE);
		char buf[128];
		int rc = -1;
		memset(buf, 0, sizeof(buf));
		ci(pb, "getprop", 4, 1, root, P("model"), P(buf), sizeof(buf), &rc);
		CHECK(rc == OF_CI_OK && strcmp(buf, "PowerBook3,2") == 0);
		CHECK(of_dt_finddevice(pb, "/pci/mac-io/via-pmu") != OF_INVALID_PHANDLE);
		CHECK(of_dt_finddevice(pb, "/pci/mac-io/via-cuda") == OF_INVALID_PHANDLE);
		CHECK(of_dt_finddevice(pb, "/pci/mac-io/via-pmu/power-mgt") != OF_INVALID_PHANDLE);
		CHECK(of_dt_finddevice(pb, "/pci/mac-io/via-pmu/rtc") != OF_INVALID_PHANDLE);
		CHECK(of_dt_finddevice(pb, "/pci/mac-io/gpio/extint-gpio1") != OF_INVALID_PHANDLE);
		CHECK(of_dt_finddevice(pb, "/pci/mac-io/battery") != OF_INVALID_PHANDLE);
		CHECK(of_dt_finddevice(pb, "/pci/mac-io/backlight") != OF_INVALID_PHANDLE);
		of_ci_destroy(pb);
	}

	/* KeyLargo AWACS davbus@14000/sound node & interrupt-map check under NS_M18_DEV_AWACS. */
	{
		const char *prev_awacs = getenv("NS_M18_DEV_AWACS");
		setenv("NS_M18_DEV_AWACS", "1", 1);
		of_ci_context *nw_on = of_ci_create_core99();
		CHECK(nw_on != NULL);
		of_phandle snd = of_dt_finddevice(nw_on, "/pci@f2000000/mac-io@c/davbus@14000/sound");
		CHECK(snd != OF_INVALID_PHANDLE);
		of_phandle davbus = of_dt_finddevice(nw_on, "/pci@f2000000/mac-io@c/davbus@14000");
		CHECK(davbus != OF_INVALID_PHANDLE);
		unsigned char ibuf[32]; memset(ibuf, 0, sizeof(ibuf));
		int rc = -1;
		of_cell ilen = ci(nw_on, "getprop", 4, 1, davbus, P("interrupts"),
		                  P(ibuf), sizeof(ibuf), &rc);
		CHECK(rc == OF_CI_OK && ilen == 24);
		CHECK(get_be32(ibuf + 0) == 0x18u && get_be32(ibuf + 8) == 0x09u &&
		      get_be32(ibuf + 16) == 0x0au);

		/* sound-objects: the counts match the entries, every entry is one we model, and an
		 * empty entry ends the list (Apple's Audio Extension reads past it otherwise). */
		char objs[512]; memset(objs, 'x', sizeof(objs));
		of_cell olen = ci(nw_on, "getprop", 4, 1, snd, P("sound-objects"),
		                  P(objs), sizeof(objs), &rc);
		CHECK(rc == OF_CI_OK && olen > 2 && olen <= sizeof(objs));
		CHECK(objs[olen - 1] == 0 && objs[olen - 2] == 0);
		unsigned outputs = 0, inputs = 0, other = 0;
		for (const char *o = objs; *o; o += strlen(o) + 1) {
			if (strncmp(o, "output ", 7) == 0) outputs++;
			else if (strncmp(o, "input ", 6) == 0) inputs++;
			else other++;
		}
		CHECK(outputs == 1 && inputs == 1 && other == 0);
		static const struct { const char *name; unsigned n; } kCounts[] = {
			{ "#-outputs", outputs }, { "#-inputs", inputs },
			{ "#-detects", 0 }, { "#-features", 0 },
		};
		for (const auto &c : kCounts) {
			unsigned char cell[4]; memset(cell, 0xff, sizeof(cell));
			ci(nw_on, "getprop", 4, 1, snd, P(c.name), P(cell), sizeof(cell), &rc);
			CHECK(rc == OF_CI_OK && get_be32(cell) == c.n);
		}
		of_ci_destroy(nw_on);

		setenv("NS_M18_DEV_AWACS", "0", 1);
		of_ci_context *nw_off = of_ci_create_core99();
		CHECK(nw_off != NULL);
		CHECK(of_dt_finddevice(nw_off, "/pci@f2000000/mac-io@c/davbus@14000") ==
		      OF_INVALID_PHANDLE);
		of_ci_destroy(nw_off);

		if (prev_awacs) setenv("NS_M18_DEV_AWACS", prev_awacs, 1);
		else unsetenv("NS_M18_DEV_AWACS");
	}

	/* #329: single-CPU Core99 G4 OF device-tree contract (double-gated). */
	{
		const char *prev_mach = getenv("NS_MACHINE");
		const char *prev_cap = getenv("NS_MACHINE_CAPABILITY");
		const char *prev_c99 = getenv("NS_EXPERIMENTAL_CORE99_G4");
		auto restore_env = [&](const char *k, const char *v) {
			if (v) setenv(k, v, 1);
			else unsetenv(k);
		};

		// 1. Lab switch alone on faithful MUST leave DT free of Core99 additions.
		setenv("NS_MACHINE", "newworld", 1);
		setenv("NS_MACHINE_CAPABILITY", "faithful", 1);
		setenv("NS_EXPERIMENTAL_CORE99_G4", "1", 1);
		of_ci_context *faith = of_ci_create_core99_for_form(false, false, false);
		CHECK(faith != NULL);
		CHECK(of_dt_finddevice(faith, "/uni-n@f8000000") == OF_INVALID_PHANDLE);
		CHECK(of_dt_finddevice(faith, "/pci/mac-io/gpio") == OF_INVALID_PHANDLE);
		of_phandle cpu_f = of_dt_finddevice(faith, "/cpus/PowerPC,G4@0");
		CHECK(cpu_f != OF_INVALID_PHANDLE);
		CHECK(of_dt_getproplen(faith, cpu_f, "state") == -1);
		CHECK(of_dt_getproplen(faith, cpu_f, "soft-reset") == -1);
		CHECK(of_dt_getproplen(faith, cpu_f, "timebase-enable") == -1);
		CHECK(of_dt_getproplen(faith, cpu_f, "cpu-interrupt-enable") == -1);
		CHECK(of_dt_getproplen(faith, cpu_f, "gpio-parent") == -1);
		of_ci_destroy(faith);

		// 2. Ordinary enhanced (lab switch off) MUST also stay free of Core99 additions.
		setenv("NS_MACHINE_CAPABILITY", "enhanced", 1);
		unsetenv("NS_EXPERIMENTAL_CORE99_G4");
		of_ci_context *enh_off = of_ci_create_core99_for_form(false, false, false);
		CHECK(enh_off != NULL);
		CHECK(of_dt_finddevice(enh_off, "/uni-n@f8000000") == OF_INVALID_PHANDLE);
		CHECK(of_dt_finddevice(enh_off, "/pci/mac-io/gpio") == OF_INVALID_PHANDLE);
		of_ci_destroy(enh_off);

		// 3. Enhanced + NS_EXPERIMENTAL_CORE99_G4=1 publishes single-CPU Core99 contract.
		setenv("NS_EXPERIMENTAL_CORE99_G4", "1", 1);
		of_ci_context *c99 = of_ci_create_core99_for_form(false, false, false);
		CHECK(c99 != NULL);
		of_phandle unin = of_dt_finddevice(c99, "/uni-n@f8000000");
		CHECK(unin != OF_INVALID_PHANDLE);
		char buf[128];
		int rc = -1;
		memset(buf, 0, sizeof(buf));
		ci(c99, "getprop", 4, 1, unin, P("compatible"), P(buf), sizeof(buf), &rc);
		CHECK(rc == OF_CI_OK && strcmp(buf, "uni-north") == 0);
		unsigned char ureg[8] = {};
		of_cell ulen = ci(c99, "getprop", 4, 1, unin, P("reg"), P(ureg), sizeof(ureg), &rc);
		CHECK(rc == OF_CI_OK && ulen == 8 &&
		      get_be32(ureg) == 0xF8000000u && get_be32(ureg + 4) == 0x01000000u);
		unsigned char rev[4] = {};
		ci(c99, "getprop", 4, 1, unin, P("device-rev"), P(rev), sizeof(rev), &rc);
		CHECK(rc == OF_CI_OK && get_be32(rev) == 7u);

		of_phandle gpio = of_dt_finddevice(c99, "/pci/mac-io/gpio@50");
		CHECK(gpio != OF_INVALID_PHANDLE);
		of_phandle cpu0 = of_dt_finddevice(c99, "/cpus/PowerPC,G4@0");
		CHECK(cpu0 != OF_INVALID_PHANDLE);
		CHECK(of_dt_finddevice(c99, "/cpus/PowerPC,G4@1") == OF_INVALID_PHANDLE);
		memset(buf, 0, sizeof(buf));
		ci(c99, "getprop", 4, 1, cpu0, P("state"), P(buf), sizeof(buf), &rc);
		CHECK(rc == OF_CI_OK && strcmp(buf, "running") == 0);

		unsigned char cell[4] = {};
		ci(c99, "getprop", 4, 1, cpu0, P("gpio-parent"), P(cell), sizeof(cell), &rc);
		CHECK(rc == OF_CI_OK && get_be32(cell) == (uint32_t)gpio);
		ci(c99, "getprop", 4, 1, cpu0, P("soft-reset"), P(cell), sizeof(cell), &rc);
		CHECK(rc == OF_CI_OK && get_be32(cell) == 0x5bu);
		ci(c99, "getprop", 4, 1, cpu0, P("timebase-enable"), P(cell), sizeof(cell), &rc);
		CHECK(rc == OF_CI_OK && get_be32(cell) == 0x73u);
		ci(c99, "getprop", 4, 1, cpu0, P("cpu-interrupt-enable"), P(cell), sizeof(cell), &rc);
		CHECK(rc == OF_CI_OK && get_be32(cell) == 0x74u);

		of_phandle aliases = of_dt_finddevice(c99, "/aliases");
		CHECK(aliases != OF_INVALID_PHANDLE);
		memset(buf, 0, sizeof(buf));
		ci(c99, "getprop", 4, 1, aliases, P("uni-n"), P(buf), sizeof(buf), &rc);
		CHECK(rc == OF_CI_OK && strcmp(buf, "/uni-n@f8000000") == 0);
		of_ci_destroy(c99);

		// 4. Laptop (is_laptop=true) + Core99 G4 preserves PMU extint-gpio1 & publishes uni-n + cpu0.
		of_ci_context *c99_lap = of_ci_create_core99_for_form(true, false, false);
		CHECK(c99_lap != NULL);
		of_phandle lap_unin = of_dt_finddevice(c99_lap, "/uni-n@f8000000");
		of_phandle lap_gpio = of_dt_finddevice(c99_lap, "/pci/mac-io/gpio@50");
		of_phandle lap_ext1 = of_dt_finddevice(c99_lap, "/pci/mac-io/gpio@50/extint-gpio1");
		of_phandle lap_cpu0 = of_dt_finddevice(c99_lap, "/cpus/PowerPC,G4@0");
		CHECK(lap_unin != OF_INVALID_PHANDLE && lap_gpio != OF_INVALID_PHANDLE &&
		      lap_ext1 != OF_INVALID_PHANDLE && lap_cpu0 != OF_INVALID_PHANDLE);
		ci(c99_lap, "getprop", 4, 1, lap_cpu0, P("gpio-parent"), P(cell), sizeof(cell), &rc);
		CHECK(rc == OF_CI_OK && get_be32(cell) == (uint32_t)lap_gpio);
		of_ci_destroy(c99_lap);

		restore_env("NS_MACHINE", prev_mach);
		restore_env("NS_MACHINE_CAPABILITY", prev_cap);
		restore_env("NS_EXPERIMENTAL_CORE99_G4", prev_c99);
	}

	printf("test_openfirmware_ci: RESULT: ALL PASS (%d checks)\n", n_pass);
	return 0;
}
