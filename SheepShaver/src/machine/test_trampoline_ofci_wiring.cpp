/*
 *  test_trampoline_ofci_wiring.cpp - NS_M18 Stage 2b T4 micro-test (G(T4)).
 *
 *  Operation NewSheep. Drives a planted guest BE-32 CHRP `call-method` array
 *  END-TO-END through the bridge the live boot uses:
 *      guest BE-32 array  -> tramp_ofci_marshal (the r5 shim marshaller)
 *                         -> of_ci_callback (the dispatcher)
 *                         -> the pinned of_call_method_fn backend
 *  exactly as ns_ofci_shim_invoke -> of_ci_callback -> backend will at the gated
 *  boot, but WITHOUT a live emulator (flat mock RAM + injected xlate). Asserts the
 *  rev-2 G(T4) contract:
 *    (i)   the dispatcher routes by service/method name to the PINNED backend
 *          (a /mmu `translate` reaches mmu_backend; a `getprop` resolves in the DT);
 *    (ii)  the /mmu recording stub LOGS the request ([S2B-MMU-STUB]) and returns
 *          its identity claim (translate phys == virt);
 *    (iii) a planted /mmu `claim` of the shim's reserved range trips the
 *          [S2B-SHIM-COLLIDE] tripwire (Stop-rule #13).
 *
 *  Standalone: links the pure marshalling core + openfirmware_ci.cpp +
 *  trampoline_ofci_backends.cpp; NO emulator/kpx_cpu dependency. Built with
 *  -DTRAMPOLINE_OFCI_SHIM_STANDALONE_TEST (the emulator shim wrapper excluded).
 */

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unistd.h>

#include "trampoline_ofci_shim.h"
#include "trampoline_ofci_backends.h"
#include "trampoline_loader.h"     /* TRAMP_SHIM_ENTRY */
#include "openfirmware_ci.h"

static int g_checks = 0, g_fail = 0;
#define CHECK(cond, msg) do { g_checks++; if (!(cond)) { \
	g_fail++; fprintf(stderr, "FAIL: %s  (%s:%d)\n", (msg), __FILE__, __LINE__); } } while (0)

/* ---- flat mock RAM + guest<->host translation (mirrors the shim test) ------- */
#define MOCK_RAM_SIZE 0x10000u
static uint8_t g_ram[MOCK_RAM_SIZE];

static uint8_t *mock_xlate(uint32_t guest_addr, void *ctx)
{
	(void)ctx;
	if (guest_addr >= MOCK_RAM_SIZE) return NULL;
	return g_ram + guest_addr;
}
static void put_be32(uint32_t off, uint32_t v)
{
	g_ram[off + 0] = (uint8_t)(v >> 24); g_ram[off + 1] = (uint8_t)(v >> 16);
	g_ram[off + 2] = (uint8_t)(v >> 8);  g_ram[off + 3] = (uint8_t)(v);
}
static uint32_t get_be32(uint32_t off)
{
	return ((uint32_t)g_ram[off + 0] << 24) | ((uint32_t)g_ram[off + 1] << 16) |
	       ((uint32_t)g_ram[off + 2] << 8)  | (uint32_t)g_ram[off + 3];
}
static void put_str(uint32_t off, const char *s) { strcpy((char *)(g_ram + off), s); }

static int g_guest_writes = 0;
static int g_guest_write_attempts = 0;
static bool mock_guest_write(uint32_t guest_addr, const void *src, uint32_t len)
{
	g_guest_write_attempts++;
	if (!src || guest_addr > MOCK_RAM_SIZE || len > MOCK_RAM_SIZE - guest_addr)
		return false;
	memcpy(g_ram + guest_addr, src, len);
	g_guest_writes++;
	return true;
}

static bool rejecting_guest_write(uint32_t guest_addr, const void *src, uint32_t len)
{
	(void)guest_addr; (void)src; (void)len;
	g_guest_write_attempts++;
	return false;
}

int main(void)
{
	char err[160];
	/* The standalone profile is paravirtual by default; pin the real NewWorld
	 * ADB surface before the first Core99 context initializes its gate cache. */
	setenv("NS_M18_OFCI_ADB", "1", 1);

	of_ci_context *ctx = of_ci_create_core99();
	CHECK(ctx != NULL, "of_ci_create_core99 context built");
	int n = tramp_ofci_install_backends(ctx);
	CHECK(n == 12, "install_backends registered the 12 pinned call-method names");

	/* The OF transport must never invent a System image when its profile omitted
	 * media.  The positive arm proves that an explicitly selected medium still
	 * supplies byte-identical sectors through the same production primitive. */
	{
		unsigned char sector[512], out[512];
		memset(sector, 0x5a, sizeof(sector));
		unsetenv("NS_M18_DISK_ISO");
		CHECK(tramp_ofci_disk_read_sectors(0, 1, out, sizeof(out)) == 0,
		      "missing NS_M18_DISK_ISO fails instead of selecting a default System");

		char path[] = "/tmp/newsheep-ofci-media.XXXXXX";
		int fd = mkstemp(path);
		CHECK(fd >= 0, "created explicit OF medium fixture");
		if (fd >= 0) {
			CHECK(write(fd, sector, sizeof(sector)) == (ssize_t)sizeof(sector),
			      "wrote explicit OF medium fixture");
			close(fd);
			setenv("NS_M18_DISK_ISO", path, 1);
			memset(out, 0, sizeof(out));
			CHECK(tramp_ofci_disk_read_sectors(0, 1, out, sizeof(out)) == 512,
			      "explicit NS_M18_DISK_ISO supplies one sector");
			CHECK(memcmp(out, sector, sizeof(out)) == 0,
			      "explicit OF medium bytes are preserved");
			unlink(path);
		}
		unsetenv("NS_M18_DISK_ISO");
	}

	/* ---- keyboard get-key-map: a real guest pointer, keyboard-only ----------
	 * OpenBIOS implements this ADB method as `( -- keymap )`, a pointer to a
	 * 32-byte table.  Exercise the production CHRP marshalling route so a host
	 * pointer cannot accidentally pass this test. */
	{
		of_ci_set_claim_arena(ctx, 0x8000, 0x9000);
		CHECK(of_dt_finddevice(ctx, "/pci@f2000000/mac-io@c/via-cuda@16000/adb/keyboard") != 0,
		      "Core99 DT contains the keyboard package");
		memset(g_ram, 0, sizeof(g_ram));
		put_str(0x2000, "open");
		put_str(0x3000, "/pci@f2000000/mac-io@c/via-cuda@16000/adb/keyboard");
		put_be32(0x1000 + 4 * 0, 0x2000);
		put_be32(0x1000 + 4 * 1, 1);
		put_be32(0x1000 + 4 * 2, 1);
		put_be32(0x1000 + 4 * 3, 0x3000);
		put_be32(0x1000 + 4 * 4, 0);
		int out_ret = -999;
		int rc = tramp_ofci_marshal(of_ci_callback, ctx, 0x1000, mock_xlate, NULL,
		                            &out_ret, err, sizeof(err));
		uint32_t kbd_ih = get_be32(0x1000 + 4 * 4);
		CHECK(rc == 0 && out_ret == OF_CI_OK && kbd_ih != 0,
		      "open keyboard yielded a live keyboard ihandle");

		/* Missing guest backing fails closed before it reserves or publishes. */
		tramp_ofci_set_guest_writer(NULL);
		put_str(0x2000, "call-method"); put_str(0x2100, "get-key-map");
		put_be32(0x1000 + 4 * 0, 0x2000); put_be32(0x1000 + 4 * 1, 2);
		put_be32(0x1000 + 4 * 2, 2); put_be32(0x1000 + 4 * 3, 0x2100);
		put_be32(0x1000 + 4 * 4, kbd_ih); put_be32(0x1000 + 4 * 5, 0xAAAAAAAA);
		put_be32(0x1000 + 4 * 6, 0xAAAAAAAA);
		rc = tramp_ofci_marshal(of_ci_callback, ctx, 0x1000, mock_xlate, NULL,
		                        &out_ret, err, sizeof(err));
		CHECK(rc == 0 && out_ret == OF_CI_OK && (int32_t)get_be32(0x1000 + 4 * 5) == OF_CI_FAIL,
		      "keyboard keymap refuses a missing guest writer");
		CHECK(get_be32(0x1000 + 4 * 6) == 0 && g_guest_writes == 0,
		      "missing writer returned no pointer and wrote no guest bytes");

		/* A non-NULL writer can still reject a span.  That failure is atomic:
		 * the next successful publication must receive the original base. */
		g_guest_writes = 0; g_guest_write_attempts = 0;
		tramp_ofci_set_guest_writer(rejecting_guest_write);
		put_be32(0x1000 + 4 * 5, 0xAAAAAAAA); put_be32(0x1000 + 4 * 6, 0xAAAAAAAA);
		rc = tramp_ofci_marshal(of_ci_callback, ctx, 0x1000, mock_xlate, NULL,
		                        &out_ret, err, sizeof(err));
		CHECK(rc == 0 && (int32_t)get_be32(0x1000 + 4 * 5) == OF_CI_FAIL &&
		      get_be32(0x1000 + 4 * 6) == 0 && g_guest_writes == 0 &&
		      g_guest_write_attempts == 1,
		      "rejecting writer returns no pointer and commits no guest write");

		g_guest_writes = 0;
		g_guest_write_attempts = 0;
		tramp_ofci_set_guest_writer(mock_guest_write);
		put_be32(0x1000 + 4 * 5, 0xAAAAAAAA); put_be32(0x1000 + 4 * 6, 0xAAAAAAAA);
		rc = tramp_ofci_marshal(of_ci_callback, ctx, 0x1000, mock_xlate, NULL,
		                        &out_ret, err, sizeof(err));
		uint32_t keymap = get_be32(0x1000 + 4 * 6);
		CHECK(rc == 0 && out_ret == OF_CI_OK && get_be32(0x1000 + 4 * 5) == 0 && keymap == 0x8000,
		      "keyboard keymap returned its reserved guest-physical pointer");
		CHECK(g_guest_writes == 1 && memcmp(g_ram + keymap, "\0\0\0\0\0\0\0\0", 8) == 0 &&
		      memcmp(g_ram + keymap + 8, "\0\0\0\0\0\0\0\0", 8) == 0 &&
		      memcmp(g_ram + keymap + 16, "\0\0\0\0\0\0\0\0", 8) == 0 &&
		      memcmp(g_ram + keymap + 24, "\0\0\0\0\0\0\0\0", 8) == 0,
		      "keyboard keymap published exactly a zeroed 32-byte table");

		put_be32(0x1000 + 4 * 5, 0xAAAAAAAA); put_be32(0x1000 + 4 * 6, 0xAAAAAAAA);
		rc = tramp_ofci_marshal(of_ci_callback, ctx, 0x1000, mock_xlate, NULL,
		                        &out_ret, err, sizeof(err));
		CHECK(rc == 0 && get_be32(0x1000 + 4 * 6) == keymap && g_guest_writes == 1,
		      "repeated keyboard keymap call returns the stable pointer without rewrites");

		/* An aligned map request from an unaligned arena must restore the exact
		 * prior cursor if publication is rejected, not merely its aligned base. */
		of_ci_context *unaligned_ctx = of_ci_create_core99();
		of_ci_set_claim_arena(unaligned_ctx, 0x8001, 0x9000);
		CHECK(tramp_ofci_install_backends(unaligned_ctx) == 12,
		      "unaligned-arena context installed the keyboard backend");
		memset(g_ram, 0, sizeof(g_ram));
		put_str(0x2000, "open");
		put_str(0x3000, "/pci@f2000000/mac-io@c/via-cuda@16000/adb/keyboard");
		put_be32(0x1000 + 4 * 0, 0x2000); put_be32(0x1000 + 4 * 1, 1);
		put_be32(0x1000 + 4 * 2, 1); put_be32(0x1000 + 4 * 3, 0x3000);
		put_be32(0x1000 + 4 * 4, 0);
		rc = tramp_ofci_marshal(of_ci_callback, unaligned_ctx, 0x1000, mock_xlate, NULL,
		                        &out_ret, err, sizeof(err));
		kbd_ih = get_be32(0x1000 + 4 * 4);
		tramp_ofci_set_guest_writer(rejecting_guest_write);
		g_guest_writes = 0; g_guest_write_attempts = 0;
		put_str(0x2000, "call-method"); put_str(0x2100, "get-key-map");
		put_be32(0x1000 + 4 * 0, 0x2000); put_be32(0x1000 + 4 * 1, 2);
		put_be32(0x1000 + 4 * 2, 2); put_be32(0x1000 + 4 * 3, 0x2100);
		put_be32(0x1000 + 4 * 4, kbd_ih); put_be32(0x1000 + 4 * 5, 0xAAAAAAAA);
		put_be32(0x1000 + 4 * 6, 0xAAAAAAAA);
		rc = tramp_ofci_marshal(of_ci_callback, unaligned_ctx, 0x1000, mock_xlate, NULL,
		                        &out_ret, err, sizeof(err));
		uint32_t original_cursor = of_ci_reserve_guest_buffer(unaligned_ctx, 1, 1, NULL);
		CHECK(rc == 0 && (int32_t)get_be32(0x1000 + 4 * 5) == OF_CI_FAIL &&
		      get_be32(0x1000 + 4 * 6) == 0 && g_guest_writes == 0 &&
		      g_guest_write_attempts == 1 && original_cursor == 0x8001,
		      "rejected aligned keymap write restores the unaligned claim cursor");
		of_ci_destroy(unaligned_ctx);
		tramp_ofci_set_guest_writer(mock_guest_write);

		/* The same method name on a non-keyboard instance must not consume space. */
		put_str(0x2000, "open"); put_str(0x3000, "/pci@f2000000/mac-io@c/nvram");
		put_be32(0x1000 + 4 * 0, 0x2000); put_be32(0x1000 + 4 * 1, 1);
		put_be32(0x1000 + 4 * 2, 1); put_be32(0x1000 + 4 * 3, 0x3000);
		put_be32(0x1000 + 4 * 4, 0);
		rc = tramp_ofci_marshal(of_ci_callback, ctx, 0x1000, mock_xlate, NULL,
		                        &out_ret, err, sizeof(err));
		uint32_t nvram_ih = get_be32(0x1000 + 4 * 4);
		put_str(0x2000, "call-method"); put_str(0x2100, "get-key-map");
		put_be32(0x1000 + 4 * 0, 0x2000); put_be32(0x1000 + 4 * 1, 2);
		put_be32(0x1000 + 4 * 2, 2); put_be32(0x1000 + 4 * 3, 0x2100);
		put_be32(0x1000 + 4 * 4, nvram_ih); put_be32(0x1000 + 4 * 5, 0xAAAAAAAA);
		put_be32(0x1000 + 4 * 6, 0xAAAAAAAA);
		rc = tramp_ofci_marshal(of_ci_callback, ctx, 0x1000, mock_xlate, NULL,
		                        &out_ret, err, sizeof(err));
		CHECK(rc == 0 && (int32_t)get_be32(0x1000 + 4 * 5) == OF_CI_FAIL &&
		      get_be32(0x1000 + 4 * 6) == 0 && g_guest_writes == 0,
		      "non-keyboard ihandle is refused without a new allocation or write");

		/* A fresh, deliberately too-small claim arena exercises the backend's
		 * exhaustion path rather than a generic allocator unit in isolation. */
		of_ci_context *short_ctx = of_ci_create_core99();
		of_ci_set_claim_arena(short_ctx, 0x8ff0, 0x9000);
		CHECK(tramp_ofci_install_backends(short_ctx) == 12,
		      "short-arena context installed the keyboard backend");
		memset(g_ram, 0, sizeof(g_ram));
		put_str(0x2000, "open");
		put_str(0x3000, "/pci@f2000000/mac-io@c/via-cuda@16000/adb/keyboard");
		put_be32(0x1000 + 4 * 0, 0x2000); put_be32(0x1000 + 4 * 1, 1);
		put_be32(0x1000 + 4 * 2, 1); put_be32(0x1000 + 4 * 3, 0x3000);
		put_be32(0x1000 + 4 * 4, 0);
		rc = tramp_ofci_marshal(of_ci_callback, short_ctx, 0x1000, mock_xlate, NULL,
		                        &out_ret, err, sizeof(err));
		kbd_ih = get_be32(0x1000 + 4 * 4);
		put_str(0x2000, "call-method"); put_str(0x2100, "get-key-map");
		put_be32(0x1000 + 4 * 0, 0x2000); put_be32(0x1000 + 4 * 1, 2);
		put_be32(0x1000 + 4 * 2, 2); put_be32(0x1000 + 4 * 3, 0x2100);
		put_be32(0x1000 + 4 * 4, kbd_ih); put_be32(0x1000 + 4 * 5, 0xAAAAAAAA);
		put_be32(0x1000 + 4 * 6, 0xAAAAAAAA); g_guest_writes = 0;
		rc = tramp_ofci_marshal(of_ci_callback, short_ctx, 0x1000, mock_xlate, NULL,
		                        &out_ret, err, sizeof(err));
		CHECK(rc == 0 && (int32_t)get_be32(0x1000 + 4 * 5) == OF_CI_FAIL &&
		      get_be32(0x1000 + 4 * 6) == 0 && g_guest_writes == 0,
		      "exhausted keyboard claim span returns no pointer and writes nothing");
		of_ci_destroy(short_ctx);
	}

	/* ---- (i)+(ii): /mmu translate routes to the MINIMALLY-REAL backend ------
	 * NS_M18 S1-bringup: the /mmu backend is V=P (phys==virt) for addresses
	 * inside a published guest RAM/ROM aperture, and NOT-MAPPED outside it.
	 * Publish a RAM window covering VIRT so the in-aperture identity path is
	 * exercised; a second sub-case asserts the out-of-aperture NOT-MAPPED path.
	 * call-method array at 0x1000:
	 *   [0]=0x2000(->"call-method") [1]=n_args=3 [2]=n_rets=4
	 *   [3]=0x2100(->"translate" method name) [4]=0x7 ihandle
	 *   [5]=0x68001234 virt(scalar nested arg0)
	 *   [6]=catch [7]=phys [8]=mode [9]=out3 (rets) -- the real 9.0.1 Trampoline
	 *   passes n_rets=4. out[3] CARRIES phys on success (the IC vectormasktable
	 *   marshaller 0x20dcc0 routes out[3] -> r4=&G->[0xa8] expecting phys; proven by
	 *   the 0x011830a8 watchpoint 2026-06-15). A nonzero phys is also Forth-truthy
	 *   for the boot-info success branch; a NOT-MAPPED miss writes out[3]=0 (false). */
	{
		/* RAM window [0x68000000, +0x01000000) covers VIRT below; ROM unused. */
		tramp_ofci_set_mmu_extent(0x68000000u, 0x01000000u, 0x50000000u, 0x00500000u);

		memset(g_ram, 0, sizeof(g_ram));
		put_str(0x2000, "call-method");
		put_str(0x2100, "translate");
		const uint32_t VIRT = 0x68001234u;
		put_be32(0x1000 + 4 * 0, 0x2000);
		put_be32(0x1000 + 4 * 1, 3);
		put_be32(0x1000 + 4 * 2, 4);
		put_be32(0x1000 + 4 * 3, 0x2100);
		put_be32(0x1000 + 4 * 4, 0x7);
		put_be32(0x1000 + 4 * 5, VIRT);
		put_be32(0x1000 + 4 * 6, 0xAAAAAAAA);   /* catch (overwritten) */
		put_be32(0x1000 + 4 * 7, 0xAAAAAAAA);   /* phys */
		put_be32(0x1000 + 4 * 8, 0xAAAAAAAA);   /* mode */
		put_be32(0x1000 + 4 * 9, 0xAAAAAAAA);   /* out3 (= phys on hit) */

		int out_ret = -999;
		int rc = tramp_ofci_marshal(of_ci_callback, ctx, 0x1000, mock_xlate, NULL,
		                            &out_ret, err, sizeof(err));
		CHECK(rc == 0, "marshal of /mmu translate call-method succeeded");
		CHECK(out_ret == OF_CI_OK, "dispatcher resolved call-method -> backend (OF_CI_OK)");
		/* catch-result cell == 0 (the backend's success code), proving the dispatcher
		 * routed to a registered backend (an UNREGISTERED method -> OF_CI_FAIL). */
		CHECK(get_be32(0x1000 + 4 * 6) == 0, "catch-result == 0 (routed to mmu_backend)");
		/* (ii) V=P identity: phys == virt written back BE-32 for in-aperture virt */
		CHECK(get_be32(0x1000 + 4 * 7) == VIRT, "/mmu translate returned phys == virt (V=P in-aperture)");
		CHECK(get_be32(0x1000 + 4 * 8) != 0, "/mmu translate returned a non-zero cacheable-RW mode");
		CHECK(get_be32(0x1000 + 4 * 9) == VIRT, "/mmu translate out[3] carries phys==virt in-aperture (IC marshaller routes out[3] to r4=&G->[0xa8]; also Forth-truthy for boot-info)");
		CHECK(of_ci_unresolved_count(ctx) == 0, "translate did NOT bump the unresolved counter");

		/* (ii-b) out-of-aperture virt -> NOT-MAPPED (phys==0), honest about the
		 * V=P boundary (does NOT fabricate a PA). */
		const uint32_t OOB = 0x90000000u;
		put_be32(0x1000 + 4 * 5, OOB);
		put_be32(0x1000 + 4 * 7, 0xAAAAAAAA);
		put_be32(0x1000 + 4 * 9, 0xAAAAAAAA);   /* out3 (overwritten -> 0/false on miss) */
		out_ret = -999;
		rc = tramp_ofci_marshal(of_ci_callback, ctx, 0x1000, mock_xlate, NULL,
		                        &out_ret, err, sizeof(err));
		CHECK(rc == 0 && out_ret == OF_CI_OK, "marshal of out-of-aperture translate succeeded");
		CHECK(get_be32(0x1000 + 4 * 7) == 0, "/mmu translate out-of-aperture -> phys == 0 (NOT-MAPPED)");
		CHECK(get_be32(0x1000 + 4 * 9) == 0, "/mmu translate out-of-aperture out[3]==0 (NOT-MAPPED -> false; boot-info discards)");
	}

	/* ---- (i): getprop resolves in the DT (no backend) ----------------------- */
	{
		memset(g_ram, 0, sizeof(g_ram));
		put_str(0x2000, "finddevice");
		put_str(0x3000, "/pci/mac-io");
		put_be32(0x1000 + 4 * 0, 0x2000);
		put_be32(0x1000 + 4 * 1, 1);
		put_be32(0x1000 + 4 * 2, 1);
		put_be32(0x1000 + 4 * 3, 0x3000);
		put_be32(0x1000 + 4 * 4, 0);
		int out_ret = -999;
		int rc = tramp_ofci_marshal(of_ci_callback, ctx, 0x1000, mock_xlate, NULL,
		                            &out_ret, err, sizeof(err));
		CHECK(rc == 0 && out_ret == OF_CI_OK, "finddevice('/pci/mac-io') resolved in the DT");
		uint32_t ph = get_be32(0x1000 + 4 * 4);
		CHECK(ph != 0 && ph != 0xFFFFFFFFu, "finddevice yielded a real mac-io phandle");

		/* getprop(ph, "device_type", buf, buflen) through the same path */
		memset(g_ram, 0, sizeof(g_ram));
		put_str(0x2000, "getprop");
		put_str(0x3000, "device_type");
		put_be32(0x1000 + 4 * 0, 0x2000);
		put_be32(0x1000 + 4 * 1, 4);
		put_be32(0x1000 + 4 * 2, 1);
		put_be32(0x1000 + 4 * 3, ph);
		put_be32(0x1000 + 4 * 4, 0x3000);
		put_be32(0x1000 + 4 * 5, 0x4000);   /* buf */
		put_be32(0x1000 + 4 * 6, 0x40);     /* buflen */
		put_be32(0x1000 + 4 * 7, 0);
		rc = tramp_ofci_marshal(of_ci_callback, ctx, 0x1000, mock_xlate, NULL,
		                        &out_ret, err, sizeof(err));
		CHECK(rc == 0 && out_ret == OF_CI_OK, "getprop resolved in the DT (no backend)");
		int len = (int)get_be32(0x1000 + 4 * 7);
		CHECK(len > 0, "getprop returned a property length");
		CHECK(strcmp((const char *)(g_ram + 0x4000), "mac-io") == 0,
		      "getprop wrote 'mac-io' through the aliased guest buffer");
		CHECK(of_ci_unresolved_count(ctx) == 0, "DT queries left unresolved counter at 0");
	}

	/* ---- (iii): /mmu claim of the reserved shim page trips the tripwire ------
	 * The stub leaves the STOP hook NULL (default), so the collision is observable
	 * via the catch code + tramp_ofci_collision_count() instead of an abort. */
	{
		const uint32_t relocated_shim = 0x0020d000u;
		tramp_ofci_set_shim_entry(relocated_shim);
		CHECK(tramp_ofci_collision_count() == 0, "no collision before the planted claim");
		memset(g_ram, 0, sizeof(g_ram));
		put_str(0x2000, "call-method");
		put_str(0x2100, "claim");
		put_be32(0x1000 + 4 * 0, 0x2000);
		put_be32(0x1000 + 4 * 1, 4);             /* n_args: method, ihandle, base, size */
		put_be32(0x1000 + 4 * 2, 2);             /* n_rets: catch, base */
		put_be32(0x1000 + 4 * 3, 0x2100);        /* "claim" */
		put_be32(0x1000 + 4 * 4, 0x9);           /* ihandle */
		put_be32(0x1000 + 4 * 5, relocated_shim + 0x10); /* base INSIDE the selected shim page */
		put_be32(0x1000 + 4 * 6, 0x100);         /* size */
		put_be32(0x1000 + 4 * 7, 0);             /* catch */
		put_be32(0x1000 + 4 * 8, 0);             /* base ret */

		int out_ret = -999;
		int rc = tramp_ofci_marshal(of_ci_callback, ctx, 0x1000, mock_xlate, NULL,
		                            &out_ret, err, sizeof(err));
		CHECK(rc == 0, "marshal of the colliding /mmu claim completed (no marshal refusal)");
		CHECK(out_ret == OF_CI_OK, "dispatcher still routed the claim to mmu_backend");
		/* the catch-result cell carries the collide code (the tripwire's signal) */
		CHECK((int32_t)get_be32(0x1000 + 4 * 7) == TRAMP_OFCI_MMU_COLLIDE,
		      "catch-result == TRAMP_OFCI_MMU_COLLIDE (the shim-page tripwire fired)");
		CHECK(tramp_ofci_collision_count() == 1, "[S2B-SHIM-COLLIDE] tripwire fired exactly once");
	}

	/* ---- (iii control): a /mmu claim well OUTSIDE the shim page does NOT trip - */
	{
		memset(g_ram, 0, sizeof(g_ram));
		put_str(0x2000, "call-method");
		put_str(0x2100, "claim");
		put_be32(0x1000 + 4 * 0, 0x2000);
		put_be32(0x1000 + 4 * 1, 4);
		put_be32(0x1000 + 4 * 2, 2);
		put_be32(0x1000 + 4 * 3, 0x2100);
		put_be32(0x1000 + 4 * 4, 0x9);
		put_be32(0x1000 + 4 * 5, 0x68000000);    /* high kernel arena, NOT the shim page */
		put_be32(0x1000 + 4 * 6, 0x1000);
		put_be32(0x1000 + 4 * 7, 0);
		put_be32(0x1000 + 4 * 8, 0);
		int out_ret = -999;
		int rc = tramp_ofci_marshal(of_ci_callback, ctx, 0x1000, mock_xlate, NULL,
		                            &out_ret, err, sizeof(err));
		CHECK(rc == 0 && out_ret == OF_CI_OK, "non-colliding /mmu claim resolved");
		CHECK(get_be32(0x1000 + 4 * 7) == 0, "non-colliding claim catch-result == 0");
		CHECK(get_be32(0x1000 + 4 * 8) == 0x68000000, "claim returned the requested base (identity)");
		CHECK(tramp_ofci_collision_count() == 1, "no NEW collision from the safe claim");
	}

	/* ---- /mmu=S1 slice 2: a non-identity `map` then an in-range `translate` -----
	 * Drives map -> mmu_backend (records into g_maps AND, under NS_M18_MMU_S1, into the pml
	 * shadow via pml_record_of_map) then a translate of an in-range EA -> the recorded phys.
	 * The stub behavior asserted here is GATE-INDEPENDENT; run with NS_M18_MMU_S1=1 to ALSO
	 * emit the [S2B-MMU-S1] map=AGREE shadow line (pml_route returns the same recorded phys).
	 * VIRT_MAP is inside the published RAM aperture, so the recorded-map precedence over the
	 * V=P identity path is what makes phys != virt here. */
	{
		const uint32_t VIRT_MAP = 0x68500000u, PHYS_MAP = 0xf3000000u, MSIZE = 0x1000u, MODE = 0x2au;
		memset(g_ram, 0, sizeof(g_ram));
		put_str(0x2000, "call-method");
		put_str(0x2100, "map");
		put_be32(0x1000 + 4 * 0, 0x2000);
		put_be32(0x1000 + 4 * 1, 6);             /* n_args: method, ihandle, mode, size, virt, phys */
		put_be32(0x1000 + 4 * 2, 1);             /* n_rets: catch */
		put_be32(0x1000 + 4 * 3, 0x2100);        /* "map" */
		put_be32(0x1000 + 4 * 4, 0x7);           /* ihandle */
		put_be32(0x1000 + 4 * 5, MODE);          /* in[0]=mode */
		put_be32(0x1000 + 4 * 6, MSIZE);         /* in[1]=size */
		put_be32(0x1000 + 4 * 7, VIRT_MAP);      /* in[2]=virt */
		put_be32(0x1000 + 4 * 8, PHYS_MAP);      /* in[3]=phys */
		put_be32(0x1000 + 4 * 9, 0xAAAAAAAA);    /* catch */
		int out_ret = -999;
		int rc = tramp_ofci_marshal(of_ci_callback, ctx, 0x1000, mock_xlate, NULL,
		                            &out_ret, err, sizeof(err));
		CHECK(rc == 0 && out_ret == OF_CI_OK, "/mmu map (non-identity) routed to mmu_backend");
		CHECK(get_be32(0x1000 + 4 * 9) == 0, "/mmu map catch-result == 0 (no shim collision)");

		memset(g_ram, 0, sizeof(g_ram));
		put_str(0x2000, "call-method");
		put_str(0x2100, "translate");
		const uint32_t INR = VIRT_MAP + 0x40u;
		put_be32(0x1000 + 4 * 0, 0x2000);
		put_be32(0x1000 + 4 * 1, 3);
		put_be32(0x1000 + 4 * 2, 4);
		put_be32(0x1000 + 4 * 3, 0x2100);
		put_be32(0x1000 + 4 * 4, 0x7);
		put_be32(0x1000 + 4 * 5, INR);
		put_be32(0x1000 + 4 * 6, 0xAAAAAAAA);
		put_be32(0x1000 + 4 * 7, 0xAAAAAAAA);
		put_be32(0x1000 + 4 * 8, 0xAAAAAAAA);
		put_be32(0x1000 + 4 * 9, 0xAAAAAAAA);
		out_ret = -999;
		rc = tramp_ofci_marshal(of_ci_callback, ctx, 0x1000, mock_xlate, NULL,
		                        &out_ret, err, sizeof(err));
		CHECK(rc == 0 && out_ret == OF_CI_OK, "in-range translate after map succeeded");
		CHECK(get_be32(0x1000 + 4 * 7) == PHYS_MAP + 0x40u,
		      "/mmu translate honors the recorded non-identity map (phys = recorded phys + offset)");
		CHECK(get_be32(0x1000 + 4 * 9) == PHYS_MAP + 0x40u,
		      "/mmu translate out[3] carries the recorded phys (IC marshaller route)");
	}

	of_ci_destroy(ctx);
	printf("test_trampoline_ofci_wiring: %d checks, %d failures\n", g_checks, g_fail);
	return g_fail ? 1 : 0;
}
