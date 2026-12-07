/*
 *  ns_lowmem_write_obs.cpp -- NS_LOWMEM_WRITE_OBS recorder and exit report (#1959).
 *
 *  Contract, agents, witness and blind spots: include/ns_lowmem_write_obs.h.  This file is
 *  the mechanism.  Constraints: fixed static storage only (no allocation on the CPU thread),
 *  CPU-thread only, and a report that never reads guest memory (safe after RAM release).
 */
#include "ns_lowmem_write_obs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifndef NS_LMWO_STANDALONE_TEST
#include "ns_exit_dumps.h"
#endif

namespace {

struct Rec {
	uint32_t t_ms;
	uint32_t ea;
	uint32_t pa;
	uint32_t pc;
	uint16_t af0;
	uint8_t agent;
	uint8_t width;
};

struct Page {
	uint32_t hits[NS_LMWO_AGENTS];
	uint32_t hits_pre;
	Rec first;
	Rec last[NS_LMWO_PAGE_LAST];
	uint32_t last_n;   /* total stored into last[] (ring index = last_n % N) */
};

uint32_t g_end = NS_LMWO_LOW_END;
int g_env_read, g_end_explicit;
int g_armed;                     /* 0 = off, 1 = armed */
char g_path[512];
uint16_t (*g_af0)(void);
uint64_t (*g_clock)(void);
uint64_t g_t0_ms;

uint64_t g_consulted[NS_LMWO_AGENTS], g_consulted_pre[NS_LMWO_AGENTS];
uint64_t g_hits[NS_LMWO_AGENTS], g_hits_pre[NS_LMWO_AGENTS];
uint64_t g_first_consulted_ms[NS_LMWO_AGENTS];
int g_bomb;                      /* first bomb-shaped DSErrCode seen */
uint16_t g_bomb_value;
uint64_t g_bomb_ms;

Page g_page[NS_LMWO_MAX_PAGES];
uint8_t g_bitmap_pre[NS_LMWO_MAX_END / 8];   /* bytes written by a pre-bomb hit */
Rec g_first_hits[NS_LMWO_GLOBAL_RING];
uint32_t g_first_n;
Rec g_last_hits[NS_LMWO_GLOBAL_RING];
uint64_t g_last_n;

const char *const k_names[NS_LMWO_AGENTS] = { "pte", "dr0i", "dr0j", "dma", "hle", "vmc" };

uint64_t mono_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

uint32_t now_rel_ms(void)
{
	const uint64_t now = g_clock ? g_clock() : mono_ms();
	return (uint32_t)(now - g_t0_ms);
}

void print_rec(FILE *f, const char *tag, const Rec &r)
{
	fprintf(f, "%s{agent=%s t_ms=%u ea=%08x pa=%08x w=%u pc=%08x af0=%04x}", tag,
	        r.agent < NS_LMWO_AGENTS ? k_names[r.agent] : "?", r.t_ms, r.ea, r.pa,
	        (unsigned)r.width, r.pc, (unsigned)r.af0);
}

void arm_hooks(void)
{
	ns_lmwo_hook_gdm = ns_lmwo_note;
	ns_lmwo_hook_ppc = ns_lmwo_note;
	ns_lmwo_hook_jit = ns_lmwo_note;
	ns_lmwo_hook_vmgb = ns_lmwo_note;
	ns_lmwo_hook_vm = ns_lmwo_note;
}

} // namespace

#ifdef NS_LMWO_STANDALONE_TEST
/* The unit test links no hooked translation unit, so it owns the pointer definitions. */
ns_lmwo_hook_fn ns_lmwo_hook_gdm, ns_lmwo_hook_ppc, ns_lmwo_hook_jit, ns_lmwo_hook_vmgb, ns_lmwo_hook_vm;
#endif

extern "C" const char *ns_lmwo_agent_name(int agent)
{
	return agent >= 0 && agent < NS_LMWO_AGENTS ? k_names[agent] : "?";
}

extern "C" void ns_lmwo_note(int agent, uint32_t ea, uint32_t pa, uint32_t width, uint32_t pc)
{
	if (!g_armed || agent < 0 || agent >= NS_LMWO_AGENTS)
		return;
	/* Latch the bomb split BEFORE counting, so the write that happens at the same instant
	 * the guest's DSErrCode already reads a bomb value counts as post-bomb (conservative for
	 * a SUPPORTED verdict, which needs a hit strictly before the bomb). */
	uint16_t af0 = 0xffffu;
	if (g_af0) {
		af0 = g_af0();
		if (!g_bomb && ns_lmwo_af0_is_bomb(af0)) {
			g_bomb = 1;
			g_bomb_value = af0;
			g_bomb_ms = now_rel_ms();
		}
	}
	if (g_consulted[agent]++ == 0)
		g_first_consulted_ms[agent] = now_rel_ms();
	if (!g_bomb)
		++g_consulted_pre[agent];
	if (!ns_lmwo_is_hit_bounded(agent, ea, pa, g_end))
		return;
	++g_hits[agent];
	if (!g_bomb)
		++g_hits_pre[agent];
	Rec r;
	r.t_ms = now_rel_ms();
	r.ea = ea; r.pa = pa; r.pc = pc; r.af0 = af0;
	r.agent = (uint8_t)agent; r.width = (uint8_t)(width > 255 ? 255 : width);
	Page &p = g_page[pa >> 12];
	uint32_t total = 0;
	for (int a = 0; a < NS_LMWO_AGENTS; ++a) total += p.hits[a];
	if (total == 0)
		p.first = r;
	++p.hits[agent];
	if (!g_bomb)
		++p.hits_pre;
	p.last[p.last_n++ % NS_LMWO_PAGE_LAST] = r;
	if (!g_bomb) {
		const uint64_t end = (uint64_t)pa + (width ? width : 1);
		for (uint64_t b = pa; b < end && b < g_end; ++b)
			g_bitmap_pre[b >> 3] |= (uint8_t)(1u << (b & 7));
	}
	if (g_first_n < NS_LMWO_GLOBAL_RING)
		g_first_hits[g_first_n++] = r;
	g_last_hits[g_last_n++ % NS_LMWO_GLOBAL_RING] = r;
}

extern "C" int ns_lmwo_armed(void) { return g_armed; }

extern "C" void ns_lmwo_reset_for_test(void)
{
	g_end = NS_LMWO_LOW_END; g_env_read = 0; g_end_explicit = 0;
	g_armed = 0; g_path[0] = 0; g_af0 = 0; g_clock = 0; g_t0_ms = 0;
	memset(g_consulted, 0, sizeof g_consulted);
	memset(g_consulted_pre, 0, sizeof g_consulted_pre);
	memset(g_hits, 0, sizeof g_hits);
	memset(g_hits_pre, 0, sizeof g_hits_pre);
	memset(g_first_consulted_ms, 0, sizeof g_first_consulted_ms);
	g_bomb = 0; g_bomb_value = 0; g_bomb_ms = 0;
	memset(g_page, 0, sizeof g_page);
	memset(g_bitmap_pre, 0, sizeof g_bitmap_pre);
	g_first_n = 0; g_last_n = 0;
	ns_lmwo_hook_gdm = ns_lmwo_hook_ppc = ns_lmwo_hook_jit = ns_lmwo_hook_vmgb = ns_lmwo_hook_vm = 0;
}

extern "C" int ns_lmwo_arm_explicit(const char *path, uint16_t (*af0_reader)(void),
                                    uint64_t (*clock_ms)(void))
{
	g_path[0] = 0;
	if (path && *path) {
		strncpy(g_path, path, sizeof g_path - 1);
		g_path[sizeof g_path - 1] = 0;
	}
	g_af0 = af0_reader;
	g_clock = clock_ms;
	g_t0_ms = clock_ms ? clock_ms() : mono_ms();
	g_armed = 1;
	arm_hooks();
	return 1;
}

/* Strict manual parsing avoids strtoul's whitespace/sign acceptance and overflow. The
 * cap is storage capacity, not proof of RAM ownership or inline-store lane coverage. */
static int parse_end(const char *v, uint32_t *end)
{
	if (!v || !*v) return 0;
	if (v[0] == '0' && (v[1] == 'x' || v[1] == 'X')) v += 2;
	if (!*v) return 0;
	uint32_t n = 0;
	for (; *v; ++v) {
		unsigned d;
		if (*v >= '0' && *v <= '9') d = *v - '0';
		else if (*v >= 'a' && *v <= 'f') d = *v - 'a' + 10;
		else if (*v >= 'A' && *v <= 'F') d = *v - 'A' + 10;
		else return 0;
		if (n > (NS_LMWO_MAX_END - d) / 16u) return 0;
		n = n * 16u + d;
	}
	if (n < NS_LMWO_LOW_END) return 0;
	*end = n;
	return 1;
}

static uint32_t active_pages(void)
{
	/* The fixed cap makes ceil(end/4096) safe even for a partial final page. */
	return (g_end + 0xfffu) >> 12;
}

extern "C" int ns_lmwo_arm_from_env(uint16_t (*af0_reader)(void))
{
	if (g_env_read) return g_armed;
	g_env_read = 1;
	const char *v = getenv("NS_LOWMEM_WRITE_OBS");
	if (!v || !*v || strcmp(v, "0") == 0) {
		fprintf(stderr, "[LOWMEM-WOBS] NOT-ARMED (NS_LOWMEM_WRITE_OBS unset or 0)\n");
		return 0;
	}
	const char *end = getenv("NS_LOWMEM_WRITE_OBS_END");
	if (end && !parse_end(end, &g_end)) {
		fprintf(stderr, "[LOWMEM-WOBS] REFUSED NS_LOWMEM_WRITE_OBS_END: expected hex in [%08x,%08x] (exclusive physical end); NOT-ARMED\n",
		        NS_LMWO_LOW_END, NS_LMWO_MAX_END);
		return 0;
	}
	g_end_explicit = end != NULL;
	if (g_end_explicit)
		fprintf(stderr, "[LOWMEM-WOBS] RANGE end=%08x pages=%u cap=%08x source=NS_LOWMEM_WRITE_OBS_END\n",
		        g_end, active_pages(), NS_LMWO_MAX_END);
	ns_lmwo_arm_explicit(strcmp(v, "1") == 0 ? NULL : v, af0_reader, NULL);
	fprintf(stderr, "[LOWMEM-WOBS] ARMED low_end=%08x agents=pte,dr0i,dr0j,dma,hle,vmc "
	        "af0_split=%s file=%s\n", g_end, af0_reader ? "on" : "OFF",
	        g_path[0] ? g_path : "(stderr summary only)");
#ifndef NS_LMWO_STANDALONE_TEST
	NS_EXIT_DUMP(ns_lmwo_report);
#endif
	return 1;
}

extern "C" uint64_t ns_lmwo_consulted(int agent, int pre)
{
	if (agent < 0 || agent >= NS_LMWO_AGENTS) return 0;
	return pre ? g_consulted_pre[agent] : g_consulted[agent];
}

extern "C" uint64_t ns_lmwo_hits(int agent, int pre)
{
	if (agent < 0 || agent >= NS_LMWO_AGENTS) return 0;
	return pre ? g_hits_pre[agent] : g_hits[agent];
}

extern "C" uint32_t ns_lmwo_page_hits(uint32_t page_index, int agent)
{
	if (page_index >= active_pages() || agent < 0 || agent >= NS_LMWO_AGENTS) return 0;
	return g_page[page_index].hits[agent];
}

extern "C" int ns_lmwo_byte_written_pre_bomb(uint32_t pa)
{
	if (pa >= g_end) return 0;
	return (g_bitmap_pre[pa >> 3] >> (pa & 7)) & 1;
}

extern "C" int ns_lmwo_bomb_latched(uint16_t *value, uint64_t *t_ms)
{
	if (value) *value = g_bomb_value;
	if (t_ms) *t_ms = g_bomb_ms;
	return g_bomb;
}

/* Byte ranges written before the bomb, within one page, as "off-off" runs. */
static void print_pre_ranges(FILE *f, uint32_t page)
{
	const uint32_t base = page << 12;
	int in = 0; uint32_t start = 0; int n = 0;
	fprintf(f, " pre_bytes=[");
	for (uint32_t o = 0; o <= 0x1000; ++o) {
		const int w = o < 0x1000 && ns_lmwo_byte_written_pre_bomb(base + o);
		if (w && !in) { in = 1; start = o; }
		if (!w && in) {
			in = 0;
			if (n++ < 32) fprintf(f, "%s%03x-%03x", n > 1 ? "," : "", start, o - 1);
		}
	}
	if (n > 32) fprintf(f, ",...(%d runs)", n);
	fprintf(f, "]");
}

extern "C" void ns_lmwo_report(void)
{
	if (!g_armed)
		return;
	FILE *e = stderr;
	fprintf(e, "[LOWMEM-WOBS] SUMMARY low_end=%08x bomb_split=%s", g_end,
	        g_af0 ? "on" : "OFF");
	if (g_bomb)
		fprintf(e, " first_bomb_af0=%04x t_ms=%llu", (unsigned)g_bomb_value,
		        (unsigned long long)g_bomb_ms);
	else
		fprintf(e, " first_bomb_af0=NONE");
	fprintf(e, "\n");
	for (int a = 0; a < NS_LMWO_AGENTS; ++a) {
		fprintf(e, "[LOWMEM-WOBS] AGENT %s consulted=%llu consulted_pre_bomb=%llu hits=%llu "
		        "hits_pre_bomb=%llu first_consulted_t_ms=%llu witness=%s%s\n", k_names[a],
		        (unsigned long long)g_consulted[a], (unsigned long long)g_consulted_pre[a],
		        (unsigned long long)g_hits[a], (unsigned long long)g_hits_pre[a],
		        (unsigned long long)g_first_consulted_ms[a],
		        g_consulted[a] ? "LIVE" : "NOT-LIVE (UNMEASURED, not a zero)",
		        a == NS_LMWO_AGENT_HLE_XLATE ? " kind=possible-write(pointer handed out)" : "");
	}
	uint32_t pages = 0;
	for (uint32_t i = 0; i < active_pages(); ++i) {
		uint32_t t = 0;
		for (int a = 0; a < NS_LMWO_AGENTS; ++a) t += g_page[i].hits[a];
		if (t) ++pages;
	}
	fprintf(e, "[LOWMEM-WOBS] PAGES with_hits=%u (full table %s)\n", pages,
	        g_path[0] ? g_path : "not written: NS_LOWMEM_WRITE_OBS=1");
	for (uint32_t i = 0; i < g_first_n && i < 64; ++i) {
		fprintf(e, "[LOWMEM-WOBS] FIRST #%u ", i);
		print_rec(e, "", g_first_hits[i]);
		fprintf(e, "\n");
	}
	FILE *f = g_path[0] ? fopen(g_path, "w") : NULL;
	if (g_path[0] && !f)
		fprintf(e, "[LOWMEM-WOBS] FILE-OPEN-FAILED path=%s\n", g_path);
	if (f) {
		fprintf(f, "# NS_LOWMEM_WRITE_OBS page table (#1959). One PAGE line per physical page with hits.\n");
		if (g_end_explicit)
			fprintf(f, "range end=%08x pages=%u cap=%08x\n", g_end, active_pages(), NS_LMWO_MAX_END);
		fprintf(f, "bomb %s %04x %llu\n", g_bomb ? "LATCHED" : "NONE", (unsigned)g_bomb_value,
		        (unsigned long long)g_bomb_ms);
		for (int a = 0; a < NS_LMWO_AGENTS; ++a)
			fprintf(f, "agent %s consulted=%llu consulted_pre=%llu hits=%llu hits_pre=%llu\n",
			        k_names[a], (unsigned long long)g_consulted[a],
			        (unsigned long long)g_consulted_pre[a], (unsigned long long)g_hits[a],
			        (unsigned long long)g_hits_pre[a]);
		for (uint32_t i = 0; i < active_pages(); ++i) {
			const Page &p = g_page[i];
			uint32_t t = 0;
			for (int a = 0; a < NS_LMWO_AGENTS; ++a) t += p.hits[a];
			if (!t) continue;
			fprintf(f, "PAGE %08x pte=%u dr0i=%u dr0j=%u dma=%u hle=%u vmc=%u pre=%u", i << 12,
			        p.hits[0], p.hits[1], p.hits[2], p.hits[3], p.hits[4], p.hits[5], p.hits_pre);
			print_pre_ranges(f, i);
			print_rec(f, " first", p.first);
			const uint32_t n = p.last_n < NS_LMWO_PAGE_LAST ? p.last_n : NS_LMWO_PAGE_LAST;
			for (uint32_t k = 0; k < n; ++k)
				print_rec(f, " last",
				          p.last[(p.last_n - n + k) % NS_LMWO_PAGE_LAST]);
			fprintf(f, "\n");
		}
		const uint64_t n = g_last_n < NS_LMWO_GLOBAL_RING ? g_last_n : NS_LMWO_GLOBAL_RING;
		for (uint64_t k = 0; k < n; ++k) {
			print_rec(f, "LAST", g_last_hits[(g_last_n - n + k) % NS_LMWO_GLOBAL_RING]);
			fprintf(f, "\n");
		}
		fclose(f);
		fprintf(e, "[LOWMEM-WOBS] WROTE path=%s pages=%u\n", g_path, pages);
	}
	fflush(e);
}
