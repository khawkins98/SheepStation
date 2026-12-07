/*
 *  ns_bootstate.cpp — boot-state DIFFERENTIAL capture core (the #201-class detector)
 *
 *  See ns_bootstate.h for the WHY. This file is the DECOUPLED core: a cell table, a
 *  per-milestone snapshot accumulator, and a JSON serializer. No emulator/powerpc symbols
 *  are referenced — the caller injects a read32() reader and the boot-stage scalars — so
 *  the whole thing links and unit-tests standalone (test_ns_bootstate.cpp).
 */
#include "ns_bootstate.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ cell table ---- */
/*
 *  The state-vector. Cell names/offsets are chosen to align with the QEMU reference corpus
 *  (SheepShaver/tools/oracle-corpus/heap-diff-901.json) so the Python diff maps cell->cell
 *  without a translation layer:
 *    - lowmem globals: guest low-memory pointer cells (absolute addresses)
 *    - zone header:    offsets relative to the SysZone base (= *(0x2a6))
 *  Field offsets are the MEASURED HEAVY MemMgr tree layout (ppc-cpu.cpp S82-ZONE):
 *    +0x00 bkLim, +0x08 alloc/hFstFree, +0x0c zcbFree, +0x10 gzProc,
 *    +0x18 lo-bound, +0x20 R-child/free-head, +0x24 L-child, +0x40 hi-bound.
 */
enum cell_kind { CK_LOWMEM, CK_ZONE };

struct cell_def {
	const char *name;   /* JSON key */
	uint32_t    off;    /* CK_LOWMEM: absolute guest addr; CK_ZONE: offset from SysZone base */
	cell_kind   kind;
};

static const cell_def k_lowmem[] = {
	{ "SysZone_0x2a6",   0x2a6, CK_LOWMEM },   /* *(0x2a6) = SysZone base ptr        */
	{ "TheZone_0x118",   0x118, CK_LOWMEM },   /* current zone                       */
	{ "ApplZone_0x2aa",  0x2aa, CK_LOWMEM },   /* application zone                   */
	{ "MemTop_0x108",    0x108, CK_LOWMEM },   /* top of usable RAM                  */
	{ "ExpandMem_0x2b6", 0x2b6, CK_LOWMEM },   /* ExpandMem ptr                      */
	{ "Ticks_0x16a",     0x16a, CK_LOWMEM },   /* 60Hz tick count (liveness sanity)  */
};
static const cell_def k_zone[] = {
	{ "bkLim_+0x00",     0x00, CK_ZONE },
	{ "hFstFree_+0x08",  0x08, CK_ZONE },
	{ "zcbFree_+0x0c",   0x0c, CK_ZONE },
	{ "gzProc_+0x10",    0x10, CK_ZONE },
	{ "lo_+0x18",        0x18, CK_ZONE },
	{ "free_head_+0x20", 0x20, CK_ZONE },   /* R-child / free-list head; the #201 self-link cell */
	{ "Lchild_+0x24",    0x24, CK_ZONE },
	{ "hi_+0x40",        0x40, CK_ZONE },
};
static const int N_LOWMEM = (int)(sizeof(k_lowmem) / sizeof(k_lowmem[0]));
static const int N_ZONE   = (int)(sizeof(k_zone)   / sizeof(k_zone[0]));

/* ------------------------------------------------------------- snapshot storage ---- */

#define BS_MAX_MILESTONES 16
#define BS_ID_MAX         48

struct milestone_snap {
	char     id[BS_ID_MAX];
	uint32_t syszone_ptr;                 /* *(0x2a6), the zone base used for CK_ZONE reads */
	uint32_t lowmem[16];                  /* parallels k_lowmem                             */
	uint32_t zone[16];                    /* parallels k_zone                               */
	int      has_scalars;
	ns_bootstate_scalars sc;
};

static milestone_snap g_snaps[BS_MAX_MILESTONES];
static int  g_nsnaps  = 0;
static int  g_armed   = -1;   /* tri-state: -1 unknown, 0 off, 1 on */
static int  g_drained = 0;
static int  g_atexit_registered = 0;
static int  g_zonebuilt_done = 0;   /* one-shot latch for ns_bootstate_poll */

/* ------------------------------------------------------------------- arm check ---- */

int ns_bootstate_armed(void)
{
	if (g_armed < 0) {
		const char *e = getenv("NS_M18_BOOTSTATE");
		g_armed = (e && e[0] && !(e[0] == '0' && e[1] == '\0')) ? 1 : 0;
	}
	return g_armed;
}

/* --------------------------------------------------------------------- capture ---- */

void ns_bootstate_capture(const char *id,
                          uint32_t (*read32)(uint32_t),
                          const ns_bootstate_scalars *sc)
{
	if (!ns_bootstate_armed() || !read32) return;
	if (g_nsnaps >= BS_MAX_MILESTONES) return;

	milestone_snap *m = &g_snaps[g_nsnaps++];
	memset(m, 0, sizeof(*m));
	if (id) { strncpy(m->id, id, BS_ID_MAX - 1); m->id[BS_ID_MAX - 1] = 0; }

	/* lowmem cells (absolute) */
	for (int i = 0; i < N_LOWMEM; i++)
		m->lowmem[i] = read32(k_lowmem[i].off);

	/* zone base = *(0x2a6); read the header cells relative to it iff it looks like RAM */
	uint32_t base = m->lowmem[0];   /* SysZone_0x2a6 is index 0 */
	m->syszone_ptr = base;
	int base_ok = (base >= 0x1000 && base < 0x40000000u);
	for (int i = 0; i < N_ZONE; i++)
		m->zone[i] = base_ok ? read32(base + k_zone[i].off) : 0xffffffffu;

	if (sc) { m->has_scalars = 1; m->sc = *sc; }
}

/* --------------------------------------------------------------- zone-built poll ---- */

void ns_bootstate_poll(uint32_t (*read32)(uint32_t))
{
	if (!ns_bootstate_armed() || g_zonebuilt_done || !read32) return;
	uint32_t base = read32(0x2a6);          /* SysZone ptr */
	if (base >= 0x1000 && base < 0x40000000u) {
		g_zonebuilt_done = 1;
		ns_bootstate_capture("zone-built", read32, NULL);
	}
}

/* ----------------------------------------------------------------------- drain ---- */

static void emit_json(FILE *f)
{
	fprintf(f, "{\n");
	fprintf(f, "  \"capture\": \"heavy-bootstate\",\n");
	fprintf(f, "  \"_schema\": \"ns_bootstate/1 — diff via SheepShaver/tools/ss-bootstate-diff.py "
	           "vs oracle-corpus/heap-diff-901.json\",\n");
	fprintf(f, "  \"milestones\": [\n");
	for (int s = 0; s < g_nsnaps; s++) {
		milestone_snap *m = &g_snaps[s];
		fprintf(f, "    {\n");
		fprintf(f, "      \"id\": \"%s\",\n", m->id);

		if (m->has_scalars) {
			fprintf(f, "      \"scalars\": { \"program_max\": %u, \"dr68k\": %d, "
			           "\"dec_expiries\": %llu, \"irq_fired\": %llu },\n",
			        m->sc.program_max, (int)m->sc.dr68k,
			        (unsigned long long)m->sc.dec_expiries,
			        (unsigned long long)m->sc.irq_fired);
		}

		fprintf(f, "      \"lowmem\": {");
		for (int i = 0; i < N_LOWMEM; i++)
			fprintf(f, "%s \"%s\": \"0x%08x\"", i ? "," : "",
			        k_lowmem[i].name, m->lowmem[i]);
		fprintf(f, " },\n");

		fprintf(f, "      \"syszone_ptr\": \"0x%08x\",\n", m->syszone_ptr);

		fprintf(f, "      \"syszone_header\": {");
		for (int i = 0; i < N_ZONE; i++)
			fprintf(f, "%s \"%s\": \"0x%08x\"", i ? "," : "",
			        k_zone[i].name, m->zone[i]);
		fprintf(f, " },\n");

		/* derived, human-friendly extents (bytes) — the diff tool ignores these but they
		 * make the raw JSON readable in a log tail. bkLim - base = zone extent. */
		uint32_t base = m->syszone_ptr, bkLim = m->zone[0], zcb = m->zone[2];
		long ext = (base && bkLim != 0xffffffffu) ? (long)(bkLim - base) : -1;
		fprintf(f, "      \"_derived\": { \"extent_bytes\": %ld, \"zcbFree_bytes\": %ld }\n",
		        ext, (zcb == 0xffffffffu) ? -1L : (long)zcb);

		fprintf(f, "    }%s\n", (s + 1 < g_nsnaps) ? "," : "");
	}
	fprintf(f, "  ]\n");
	fprintf(f, "}\n");
}

void ns_bootstate_drain(void)
{
	if (!ns_bootstate_armed() || g_drained) return;
	g_drained = 1;

	/* stderr, framed so a slot-boot log can slice the block out with awk/sed. */
	fprintf(stderr, "[BOOTSTATE-JSON BEGIN] milestones=%d\n", g_nsnaps);
	emit_json(stderr);
	fprintf(stderr, "[BOOTSTATE-JSON END]\n");

	/* optional file sink when the env value is a path (contains '/' or ends in .json). */
	const char *e = getenv("NS_M18_BOOTSTATE");
	if (e && (strchr(e, '/') || strstr(e, ".json"))) {
		FILE *f = fopen(e, "w");
		if (f) { emit_json(f); fclose(f);
			fprintf(stderr, "[BOOTSTATE] wrote %s (%d milestones)\n", e, g_nsnaps);
		} else {
			fprintf(stderr, "[BOOTSTATE] WARN could not open %s for write\n", e);
		}
	}
}

void ns_bootstate_init(void)
{
	if (!ns_bootstate_armed() || g_atexit_registered) return;
	g_atexit_registered = 1;
	atexit(ns_bootstate_drain);
}

/* ------------------------------------------------------------------ test hooks ---- */

void ns_bootstate_reset_for_test(void)
{
	g_nsnaps = 0;
	g_armed = -1;
	g_drained = 0;
	g_atexit_registered = 0;
	g_zonebuilt_done = 0;
	memset(g_snaps, 0, sizeof(g_snaps));
}

int ns_bootstate_count_for_test(void) { return g_nsnaps; }
