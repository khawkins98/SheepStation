/*
 *  test_nk_checkpoint.cpp — standalone unit test for the guest-state checkpoint tool
 *
 *  Validates (non-vacuously) the snapshot/restore round-trip on synthetic regs+RAM
 *  buffers, the visit-gating, and the size-mismatch REFUSAL (the struct-drift guard).
 *  No emulator / boot dependency. Build via the machine/ Makefile TESTS list.
 */
#include "nk_checkpoint.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int g_fail = 0;
#define CHECK(cond, msg) do { \
	if (!(cond)) { fprintf(stderr, "  ! FAIL: %s\n", msg); g_fail = 1; } \
	else         { fprintf(stderr, "  ok: %s\n", msg); } \
} while (0)

#define REGS_N 256u
#define RAM_N  (64u * 1024u)

static void fill(unsigned char *b, unsigned n, unsigned seed)
{
	for (unsigned i = 0; i < n; i++) b[i] = (unsigned char)((i * 31u + seed) & 0xff);
}

int main(void)
{
	char dir[] = "/tmp/ss-ckpt-test-XXXXXX";
	if (!mkdtemp(dir)) { fprintf(stderr, "mkdtemp failed\n"); return 2; }
	setenv("NS_M18_CHECKPOINT_DIR", dir, 1);

	unsigned char regs[REGS_N], ram[RAM_N];
	fill(regs, REGS_N, 0xA5);
	fill(ram,  RAM_N,  0x3C);

	/* ---- 1. visit-gating: arm at visit 2 of pc 0x1000; visit 1 must NOT fire ---- */
	setenv("NS_M18_SNAPSHOT_AT", "0x1000:2", 1);
	ns_checkpoint_reset_for_test();
	CHECK(ns_checkpoint_snapshot_armed() == 1, "snapshot arms from NS_M18_SNAPSHOT_AT");
	ns_checkpoint_maybe_snapshot(0x2000, regs, REGS_N, ram, RAM_N); /* wrong PC */
	ns_checkpoint_maybe_snapshot(0x1000, regs, REGS_N, ram, RAM_N); /* visit 1 — no fire */
	char p[1100]; snprintf(p, sizeof(p), "%s/regs.bin", dir);
	CHECK(access(p, F_OK) != 0, "no snapshot before the target visit");
	ns_checkpoint_maybe_snapshot(0x1000, regs, REGS_N, ram, RAM_N); /* visit 2 — fires */
	CHECK(access(p, F_OK) == 0, "snapshot written on the target visit");

	/* ---- 2. round-trip restore: state must come back byte-identical ---- */
	setenv("NS_M18_RESTORE", "1", 1);
	ns_checkpoint_reset_for_test();
	unsigned char regs2[REGS_N], ram2[RAM_N];
	memset(regs2, 0, REGS_N); memset(ram2, 0, RAM_N);
	CHECK(ns_checkpoint_restore_armed() == 1, "restore arms from NS_M18_RESTORE");
	int r = ns_checkpoint_maybe_restore(regs2, REGS_N, ram2, RAM_N);
	CHECK(r == 1, "restore reports success");
	CHECK(memcmp(regs2, regs, REGS_N) == 0, "restored regs byte-identical to snapshot");
	CHECK(memcmp(ram2,  ram,  RAM_N)  == 0, "restored RAM byte-identical to snapshot");

	/* ---- 3. one-shot: a second restore attempt must NOT fire ---- */
	int r2 = ns_checkpoint_maybe_restore(regs2, REGS_N, ram2, RAM_N);
	CHECK(r2 == 0, "restore is one-shot (second attempt no-ops)");

	/* ---- 4. size-mismatch REFUSAL: wrong regs_size must be refused, guest untouched -- */
	ns_checkpoint_reset_for_test();
	unsigned char regs3[REGS_N], ram3[RAM_N];
	fill(regs3, REGS_N, 0x11); fill(ram3, RAM_N, 0x22);
	unsigned char regs3_save[REGS_N]; memcpy(regs3_save, regs3, REGS_N);
	(void)ns_checkpoint_restore_armed();
	int r3 = ns_checkpoint_maybe_restore(regs3, REGS_N + 8 /* wrong */, ram3, RAM_N);
	CHECK(r3 == 0, "restore refused on regs size mismatch");
	CHECK(memcmp(regs3, regs3_save, REGS_N) == 0, "guest regs UNTOUCHED on refusal");

	/* ---- 4a. older layout version (sizes match) => refused, guest UNTOUCHED (#3249) ---- */
	{
		char mp[1100]; snprintf(mp, sizeof(mp), "%s/meta.txt", dir);
		FILE *mf = fopen(mp, "rb");
		CHECK(mf != NULL, "reopen meta.txt");
		char meta[512] = {0};
		const size_t n = mf ? fread(meta, 1, sizeof(meta) - 1, mf) : 0;
		if (mf) fclose(mf);
		char *v = strstr(meta, "version ");
		CHECK(v != NULL && n > 0, "meta.txt carries a version line");
		const char saved = v ? v[8] : 0;
		if (v) v[8] = '1';
		mf = fopen(mp, "wb"); if (mf) { fwrite(meta, 1, n, mf); fclose(mf); }
		ns_checkpoint_reset_for_test();
		unsigned char regs5[REGS_N], ram5[RAM_N];
		fill(regs5, REGS_N, 0x33); fill(ram5, RAM_N, 0x44);
		unsigned char regs5_save[REGS_N]; memcpy(regs5_save, regs5, REGS_N);
		(void)ns_checkpoint_restore_armed();
		CHECK(ns_checkpoint_maybe_restore(regs5, REGS_N, ram5, RAM_N) == 0,
		      "restore refused on an older checkpoint layout version");
		CHECK(memcmp(regs5, regs5_save, REGS_N) == 0, "guest regs UNTOUCHED on version refusal");
		if (v) v[8] = saved;
		mf = fopen(mp, "wb"); if (mf) { fwrite(meta, 1, n, mf); fclose(mf); }
	}

	/* ---- 4b. truncated ram.bin (meta still matches) => refused, guest UNTOUCHED ---- */
	{
		/* Truncate the snapshot's ram.bin to half; meta.txt sizes stay correct so the
		 * struct-drift guard passes and the short-read guard is what must fire. */
		char rp[1100]; snprintf(rp, sizeof(rp), "%s/ram.bin", dir);
		FILE *tf = fopen(rp, "r+b");
		CHECK(tf != NULL, "reopen ram.bin to truncate");
		if (tf) { ftruncate(fileno(tf), RAM_N / 2); fclose(tf); }
		ns_checkpoint_reset_for_test();
		unsigned char regs4[REGS_N], ram4[RAM_N];
		fill(regs4, REGS_N, 0x55); fill(ram4, RAM_N, 0x66);
		unsigned char ram4_save[RAM_N]; memcpy(ram4_save, ram4, RAM_N);
		(void)ns_checkpoint_restore_armed();
		int r4 = ns_checkpoint_maybe_restore(regs4, REGS_N, ram4, RAM_N);
		CHECK(r4 == 0, "restore refused on truncated ram.bin");
		CHECK(memcmp(ram4, ram4_save, RAM_N) == 0, "guest RAM UNTOUCHED on truncated-file refusal");
	}

	/* ---- 5. unset env => disarmed (byte-identical no-op path) ---- */
	unsetenv("NS_M18_SNAPSHOT_AT");
	unsetenv("NS_M18_RESTORE");
	ns_checkpoint_reset_for_test();
	CHECK(ns_checkpoint_snapshot_armed() == 0, "snapshot disarmed when env unset");
	CHECK(ns_checkpoint_restore_armed() == 0, "restore disarmed when env unset");

	/* cleanup */
	snprintf(p, sizeof(p), "%s/regs.bin", dir); unlink(p);
	snprintf(p, sizeof(p), "%s/ram.bin",  dir); unlink(p);
	snprintf(p, sizeof(p), "%s/meta.txt", dir); unlink(p);
	rmdir(dir);

	fprintf(stderr, "test_nk_checkpoint: %s\n", g_fail ? "FAIL" : "ALL PASS");
	return g_fail;
}
