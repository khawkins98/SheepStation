/*
 *  qemu-h1-plugin.c — S1 H1 differential: SR-reload rate + EA-distribution
 *
 *  A QEMU TCG plugin (API v6, QEMU 11.x) for the NewSheep S1 fast-path spike H1
 *  refinement: on a WORKING QEMU mac99 9.x Finder boot, measure
 *    (a) the SR-reload rate — count of mtsr / mtsrin executions (mtsrin/16 ~= full
 *        16-segment-register context reloads), with a wall-clock rate; and
 *    (b) the EA-access distribution — a 1 MB-granularity histogram of guest data
 *        effective addresses, DEVICE-MMIO EXCLUDED (qemu_plugin_hwaddr_is_io).
 *  The histogram is interpreted OFFLINE against the NK-set DBAT VA ranges from
 *  docs/planning/newsheep/nk-faithful-oracle.log (those transfer — same NanoKernel
 *  programs the same DBATs on QEMU and on us; QEMU's device-MMIO addresses do NOT
 *  transfer, hence the is_io exclusion and the deliberately machine-agnostic buckets).
 *
 *  This settles H1 as a REFINEMENT (softmmu-class width + perf expectation), NOT a
 *  go/no-go — the hybrid architecture stands regardless (window per-access ~= V=P;
 *  softmmu cheap on local/TLB-resident footprints).
 *
 *  Behavioral oracle ONLY (standing qemu-rig caveat): rates/distributions transfer;
 *  absolute device addresses do not.
 *
 *  Build (no QEMU source build — links against the installed plugin header):
 *    cc -O2 -fPIC -shared -I/opt/homebrew/include \
 *       SheepShaver/tools/qemu-h1-plugin.c -o /tmp/qemu-h1-plugin.so
 *  Load (boot via the rig so the mac99 command line + assets are supplied):
 *    QEMU_EXTRA_ARGS="-plugin /tmp/qemu-h1-plugin.so -d plugin" SheepShaver/tools/qemu-rig.sh --timeout 90
 *  CAVEAT: the rig's OpenBIOS CD boot is FLAKY under QEMU 11.0.1 (~2/3 boots stall at
 *  "Trying cd:,\:tbxi…"); if the boot stalls the plugin will report little/no activity — that's the
 *  rig, not the plugin. See HANDOFF [OWED-still] (rig stabilization). Behavioral oracle only:
 *  rates/EA-distributions transfer; QEMU's device-MMIO addresses do NOT (hence the is_io exclusion).
 */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <qemu-plugin.h>

QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;

/* PPC mtsr / mtsrin opcode discriminants (primary 31; XO 210 / 242). */
#define PPC_MASK   0xfc0007feu
#define PPC_MTSR   0x7c0001a4u
#define PPC_MTSRIN 0x7c0001e4u

/* 1 MB-granularity histogram over the 32-bit guest EA space (4096 buckets). */
#define EA_BUCKETS 4096u
#define EA_SHIFT   20u

static _Atomic uint64_t g_mtsr   = 0;
static _Atomic uint64_t g_mtsrin = 0;
static _Atomic uint64_t g_ea_hist[EA_BUCKETS];
static _Atomic uint64_t g_io_excluded = 0;
static _Atomic uint64_t g_mem_total   = 0;
static time_t g_t0;

/* ---- memory-access callback: bucket the EA, exclude device-MMIO ---- */
static void mem_cb(unsigned int vcpu, qemu_plugin_meminfo_t info,
                   uint64_t vaddr, void *udata)
{
	(void)vcpu; (void)udata;
	struct qemu_plugin_hwaddr *hw = qemu_plugin_get_hwaddr(info, vaddr);
	if (hw && qemu_plugin_hwaddr_is_io(hw)) {
		g_io_excluded++;                 /* device-MMIO — excluded per scope */
		return;
	}
	g_mem_total++;
	uint32_t ea = (uint32_t)vaddr;       /* PPC EAs are 32-bit */
	g_ea_hist[(ea >> EA_SHIFT) & (EA_BUCKETS - 1)]++;
}

/* ---- per-insn execution callback: count SR writes ---- */
static void insn_exec_cb(unsigned int vcpu, void *udata)
{
	(void)vcpu;
	uintptr_t which = (uintptr_t)udata;
	if (which == 1) g_mtsr++;
	else            g_mtsrin++;
}

/* ---- translate callback: classify each insn once, attach callbacks ---- */
static void tb_trans_cb(qemu_plugin_id_t id, struct qemu_plugin_tb *tb)
{
	(void)id;
	size_t n = qemu_plugin_tb_n_insns(tb);
	for (size_t i = 0; i < n; i++) {
		struct qemu_plugin_insn *insn = qemu_plugin_tb_get_insn(tb, i);
		uint32_t raw = 0;
		qemu_plugin_insn_data(insn, &raw, sizeof(raw));
		/* guest is big-endian PPC; the plugin copies raw target bytes, so swap. */
		raw = __builtin_bswap32(raw);
		uint32_t op = raw & PPC_MASK;
		if (op == PPC_MTSR)
			qemu_plugin_register_vcpu_insn_exec_cb(insn, insn_exec_cb,
			        QEMU_PLUGIN_CB_NO_REGS, (void *)(uintptr_t)1);
		else if (op == PPC_MTSRIN)
			qemu_plugin_register_vcpu_insn_exec_cb(insn, insn_exec_cb,
			        QEMU_PLUGIN_CB_NO_REGS, (void *)(uintptr_t)2);
#ifndef H1_NO_MEM
		/* every insn gets a mem callback (fires only on actual loads/stores).
		 * EXPENSIVE: per-access cb slows TCG enough to stall the firmware boot.
		 * Build with -DH1_NO_MEM for the SR-reload-rate run (near-realtime boot to
		 * Finder); the EA-histogram run is a separate, shorter, throttled sample. */
		qemu_plugin_register_vcpu_mem_cb(insn, mem_cb, QEMU_PLUGIN_CB_NO_REGS,
		        QEMU_PLUGIN_MEM_RW, NULL);
#endif
	}
}

/* ---- exit: dump SR-reload rate + EA histogram (non-empty buckets) ---- */
static void atexit_cb(qemu_plugin_id_t id, void *udata)
{
	(void)id; (void)udata;
	time_t t1 = time(NULL);
	double secs = (double)(t1 - g_t0);
	if (secs < 1) secs = 1;
	uint64_t mtsr = g_mtsr, mtsrin = g_mtsrin;
	uint64_t reloads = mtsrin / 16;       /* 16 mtsrin == one full SR battery reload */

	char buf[512];
	snprintf(buf, sizeof(buf),
	         "\n[H1] ==== SR-reload + EA-distribution (elapsed %.0fs) ====\n"
	         "[H1] mtsr=%" PRIu64 "  mtsrin=%" PRIu64 "  full-reloads(~mtsrin/16)=%" PRIu64 "\n"
	         "[H1] rate: mtsrin=%.2f/s  full-reloads=%.2f/s\n"
	         "[H1] mem: counted=%" PRIu64 "  device-MMIO-excluded=%" PRIu64 "\n"
	         "[H1] EA histogram (1MB buckets, base:count) — interpret vs DBAT VAs offline:\n",
	         secs, mtsr, mtsrin, reloads,
	         (double)mtsrin / secs, (double)reloads / secs,
	         (uint64_t)g_mem_total, (uint64_t)g_io_excluded);
	qemu_plugin_outs(buf);

	for (uint32_t b = 0; b < EA_BUCKETS; b++) {
		uint64_t c = g_ea_hist[b];
		if (!c) continue;
		snprintf(buf, sizeof(buf), "[H1] EA 0x%08x %" PRIu64 "\n",
		         b << EA_SHIFT, c);
		qemu_plugin_outs(buf);
	}
	qemu_plugin_outs("[H1] ==== end ====\n");
}

QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id,
                                           const qemu_info_t *info,
                                           int argc, char **argv)
{
	(void)info; (void)argc; (void)argv;
	g_t0 = time(NULL);
	memset((void *)g_ea_hist, 0, sizeof(g_ea_hist));
	qemu_plugin_register_vcpu_tb_trans_cb(id, tb_trans_cb);
	qemu_plugin_register_atexit_cb(id, atexit_cb, NULL);
	return 0;
}
