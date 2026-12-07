/*
 *  nk_checkpoint.cpp — guest-state checkpoint/restore at a block-entry PC (NS_M18 S1)
 *
 *  See nk_checkpoint.h for the contract, env vars, file layout, and the honest
 *  NON-ACCEPTANCE caveat (guest RAM + CPU registers only; not host/device state).
 *
 *  Decoupled: no powerpc_registers / RAMBaseHost dependency — the caller (the JIT
 *  dispatch in ppc-cpu.cpp) passes raw (regs, ram) pointers + sizes. Gated by env;
 *  byte-identical no-op when unset (tri-state latch, parse-once, never re-getenv).
 */
#include "nk_checkpoint.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 2 (#3249): powerpc_registers moved vscr and widened the XER register, possibly at
 * the same total size, so a size match alone no longer proves a compatible layout.
 * Restore now refuses any other version. */
#define CKPT_VERSION 2

/* ---- parse-once arming state (tri-state: -1 unparsed, 0 off, 1 armed) ---- */
static int      g_snap_state   = -1;
static uint32_t g_snap_pc      = 0;
static uint32_t g_snap_visit   = 1;       /* fire on this visit (1-based) */
static uint32_t g_snap_seen    = 0;       /* visits of g_snap_pc so far */
static int      g_snap_done    = 0;

static int      g_restore_state = -1;
static int      g_restore_done  = 0;

void ns_checkpoint_reset_for_test(void)
{
	g_snap_state = -1; g_snap_pc = 0; g_snap_visit = 1; g_snap_seen = 0; g_snap_done = 0;
	g_restore_state = -1; g_restore_done = 0;
}

static const char *checkpoint_dir(void)
{
	const char *d = getenv("NS_M18_CHECKPOINT_DIR");
	return (d && d[0]) ? d : "/tmp/ss-checkpoint";
}

int ns_checkpoint_snapshot_armed(void)
{
	if (__builtin_expect(g_snap_state < 0, 0)) {
		const char *env = getenv("NS_M18_SNAPSHOT_AT");
		if (env && env[0]) {
			/* 0xPC[:VISIT] */
			char *end = NULL;
			unsigned long pc = strtoul(env, &end, 0);
			g_snap_pc = (uint32_t)pc;
			if (end && *end == ':')
				g_snap_visit = (uint32_t)strtoul(end + 1, NULL, 0);
			if (g_snap_visit == 0) g_snap_visit = 1;
			g_snap_state = 1;
			fprintf(stderr, "[CHECKPOINT] snapshot armed: pc=0x%08x visit=%u dir=%s\n",
			        g_snap_pc, g_snap_visit, checkpoint_dir());
		} else {
			g_snap_state = 0;
		}
	}
	return g_snap_state;
}

int ns_checkpoint_restore_armed(void)
{
	if (__builtin_expect(g_restore_state < 0, 0)) {
		const char *env = getenv("NS_M18_RESTORE");
		g_restore_state = (env && env[0] && env[0] != '0') ? 1 : 0;
		if (g_restore_state)
			fprintf(stderr, "[CHECKPOINT] restore armed: dir=%s\n", checkpoint_dir());
	}
	return g_restore_state;
}

static int write_file(const char *path, const void *buf, uint32_t len)
{
	FILE *f = fopen(path, "wb");
	if (!f) return -1;
	size_t w = fwrite(buf, 1, len, f);
	fclose(f);
	return (w == len) ? 0 : -1;
}

static long read_file(const char *path, void *buf, uint32_t len)
{
	FILE *f = fopen(path, "rb");
	if (!f) return -1;
	size_t r = fread(buf, 1, len, f);
	fclose(f);
	return (long)r;
}

void ns_checkpoint_maybe_snapshot(uint32_t bpc, const void *regs, uint32_t regs_size,
                                  const void *ram, uint32_t ram_size)
{
	if (g_snap_state != 1 || g_snap_done)
		return;
	if (bpc != g_snap_pc)
		return;
	if (++g_snap_seen < g_snap_visit)
		return;

	const char *dir = checkpoint_dir();
	char path[1024];

	snprintf(path, sizeof(path), "%s/regs.bin", dir);
	int rr = write_file(path, regs, regs_size);
	snprintf(path, sizeof(path), "%s/ram.bin", dir);
	int rm = write_file(path, ram, ram_size);
	snprintf(path, sizeof(path), "%s/meta.txt", dir);
	FILE *mf = fopen(path, "w");
	if (mf) {
		fprintf(mf, "version %d\npc 0x%08x\nvisit %u\nregs_size %u\nram_size %u\n",
		        CKPT_VERSION, bpc, g_snap_visit, regs_size, ram_size);
		fclose(mf);
	}

	if (rr == 0 && rm == 0 && mf) {
		fprintf(stderr, "[CHECKPOINT] SNAPSHOT taken at pc=0x%08x visit=%u "
		        "(regs=%u B, ram=%u B) -> %s\n",
		        bpc, g_snap_visit, regs_size, ram_size, dir);
	} else {
		fprintf(stderr, "[CHECKPOINT] SNAPSHOT FAILED at pc=0x%08x (regs=%d ram=%d meta=%p) "
		        "- check dir exists/writable: %s\n", bpc, rr, rm, (void *)mf, dir);
	}
	g_snap_done = 1;          /* one-shot */
}

int ns_checkpoint_maybe_restore(void *regs, uint32_t regs_size,
                                void *ram, uint32_t ram_size)
{
	if (g_restore_state != 1 || g_restore_done)
		return 0;
	g_restore_done = 1;       /* one-shot regardless of outcome (don't retry per block) */

	const char *dir = checkpoint_dir();
	char path[1024];

	/* Validate sizes against meta BEFORE touching guest state (fail-loud, no
	 * partial restore). Guards powerpc_registers struct drift across builds. */
	uint32_t meta_regs = 0, meta_ram = 0, meta_pc = 0, meta_version = 0;
	snprintf(path, sizeof(path), "%s/meta.txt", dir);
	FILE *mf = fopen(path, "r");
	if (!mf) {
		fprintf(stderr, "[CHECKPOINT] RESTORE refused: no meta.txt in %s\n", dir);
		return 0;
	}
	char line[128];
	while (fgets(line, sizeof(line), mf)) {
		if (!strncmp(line, "version ", 8))    meta_version = (uint32_t)strtoul(line + 8, NULL, 0);
		else if (!strncmp(line, "pc ", 3))    meta_pc   = (uint32_t)strtoul(line + 3, NULL, 0);
		else if (!strncmp(line, "regs_size ", 10)) meta_regs = (uint32_t)strtoul(line + 10, NULL, 0);
		else if (!strncmp(line, "ram_size ", 9))   meta_ram  = (uint32_t)strtoul(line + 9, NULL, 0);
	}
	fclose(mf);

	if (meta_version != CKPT_VERSION) {
		fprintf(stderr, "[CHECKPOINT] RESTORE refused: meta version %u vs current %d "
		        "(register layout changed) - rebuild/re-snapshot\n", meta_version, CKPT_VERSION);
		return 0;
	}
	if (meta_regs != regs_size || meta_ram != ram_size) {
		fprintf(stderr, "[CHECKPOINT] RESTORE refused: size mismatch "
		        "(meta regs=%u ram=%u vs current regs=%u ram=%u) - rebuild/re-snapshot\n",
		        meta_regs, meta_ram, regs_size, ram_size);
		return 0;
	}

	/* Stage BOTH files into temp buffers and verify full reads BEFORE touching guest
	 * state, so a truncated/missing ram.bin/regs.bin leaves the guest UNTOUCHED (the
	 * meta size guard above only covers struct drift, not file truncation). Only on a
	 * fully-validated read do we memcpy into the live regs/ram. */
	void *tmp_ram = malloc(ram_size);
	void *tmp_regs = malloc(regs_size);
	if (!tmp_ram || !tmp_regs) {
		free(tmp_ram); free(tmp_regs);
		fprintf(stderr, "[CHECKPOINT] RESTORE refused: temp alloc failed "
		        "(ram=%u regs=%u) - guest untouched\n", ram_size, regs_size);
		return 0;
	}
	snprintf(path, sizeof(path), "%s/ram.bin", dir);
	long gotram = read_file(path, tmp_ram, ram_size);
	snprintf(path, sizeof(path), "%s/regs.bin", dir);
	long gotregs = read_file(path, tmp_regs, regs_size);

	if (gotram != (long)ram_size || gotregs != (long)regs_size) {
		fprintf(stderr, "[CHECKPOINT] RESTORE refused: short/missing read "
		        "(ram=%ld/%u regs=%ld/%u) - guest UNTOUCHED\n",
		        gotram, ram_size, gotregs, regs_size);
		free(tmp_ram); free(tmp_regs);
		return 0;
	}

	/* Commit: both reads validated full. */
	memcpy(ram, tmp_ram, ram_size);
	memcpy(regs, tmp_regs, regs_size);
	free(tmp_ram); free(tmp_regs);

	fprintf(stderr, "[CHECKPOINT] RESTORED guest state from %s (pc=0x%08x, regs=%u B, "
	        "ram=%u B) - skipping OF/BootX/Trampoline\n", dir, meta_pc, regs_size, ram_size);
	fprintf(stderr, "[CHECKPOINT] WARNING: RAM+regs restore does NOT capture host/device state "
	        "(OF-CI ctx, MMIO/Cuda/VIA, JIT block cache). Round-trip equivalence is UNVALIDATED for "
	        "the NK MMU path: a 2026-06-15 test DIVERGED from the cold-boot wall (restored run ran "
	        "further + faulted at a different PC). Do NOT trust a restored-boot 'bug' as a real S1 "
	        "bug until the host-state gap is resolved.\n");
	return 1;
}
