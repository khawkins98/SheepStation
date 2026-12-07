/*
 *  ns_fp_tbstore_watch.cpp -- NS_FP_TBSTORE_WATCH recorder and exit report (#1959 step 2), plus
 *  the #1937/#1959 step-3 extension (native mode, lanes, rings, T1/T2 crash-moment captures).
 *
 *  Contract, witness and blind spots: include/ns_fp_tbstore_watch.h.  This file is the
 *  mechanism.  Constraints: fixed static storage (the stream file is the only I/O on the CPU
 *  thread outside a trigger, buffered, flushed at most once a second and at the bomb latch),
 *  CPU thread only, and a report that never reads guest memory (safe after RAM release).
 *  Only a trigger reads guest memory, while the guest is live.
 */
#include "ns_fp_tbstore_watch.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifndef NS_FPTB_STANDALONE_TEST
#include "ns_exit_dumps.h"
#endif

namespace {

struct PcSlot {
	uint32_t pc;
	uint32_t count;       /* matched stores from this PC, any target */
	uint32_t low;         /* matched stores from this PC into low */
	uint32_t first_ea, last_ea;
	uint64_t last_bits;
	uint32_t first_t_ms, last_t_ms;
	uint32_t op;
};

struct Rec {
	ns_fptb_store_t s;
	uint32_t t_ms;
	uint16_t af0;
	uint64_t seq;
	uint64_t tb_now;
};

/* Extension ring record: any TB-shaped store or load, any target. */
struct XRec {
	uint32_t t_ms;
	uint32_t pc, lr, ea, base;
	uint64_t bits;
	uint16_t af0;
	uint8_t lane, route, ra, flags;   /* flags: 1 base_ok, 2 update form, 4 X-form */
};

int g_armed;
char g_path[512];
FILE *g_file;
uint16_t (*g_af0)(void);
uint64_t (*g_tb)(void);
uint64_t (*g_clock)(void);
uint64_t g_t0_ms, g_last_flush_ms;

uint64_t g_n[3][NS_FPTB_ROUTES][2];   /* [consulted|matched|low][route][all|pre] */
uint64_t g_first_consulted_ms[NS_FPTB_ROUTES];
int g_bomb;
uint16_t g_bomb_value;
uint64_t g_bomb_ms, g_bomb_seq;
uint64_t g_lines, g_dropped, g_seq, g_pc_overflow;

PcSlot g_pcs[NS_FPTB_PC_SLOTS];
Rec g_ring[NS_FPTB_RING];
uint64_t g_ring_n;

/* ---- extension state ---- */
int g_ext;                 /* lanes/rings/triggers armed */
int g_native;              /* NS_FP_TBSTORE_MODE=native */
char g_prefix[480];        /* NS_FP_TBSTORE_RAMDUMP */
ns_fptb_host_ops g_ops;
uint64_t g_lane_seen[NS_FPTB_LANES][NS_FPTB_KINDS];
uint64_t g_lane_matched[NS_FPTB_LANES][NS_FPTB_KINDS];
uint64_t g_lane_first_ms[NS_FPTB_LANES];
XRec g_xring[NS_FPTB_KINDS][NS_FPTB_XRING];
uint64_t g_xring_n[NS_FPTB_KINDS];
uint64_t g_trig[NS_FPTB_TRIGGERS];
uint64_t g_t1_by_pc, g_t1_by_dar;
int g_image_done[NS_FPTB_TRIGGERS];
int g_reported;

const char *const k_route[NS_FPTB_ROUTES] = { "flat", "canonical", "native" };
const char *const k_lane[NS_FPTB_LANES] = {
	"cached", "interp", "jit_bridge", "ijit_bridge", "jit", "ijit"
};
const char *const k_kind[NS_FPTB_KINDS] = { "store", "load" };
const char *const k_trig[NS_FPTB_TRIGGERS] = { "T1", "T2" };

uint64_t mono_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

uint64_t now_abs_ms(void) { return g_clock ? g_clock() : mono_ms(); }
uint32_t now_rel_ms(void) { return (uint32_t)(now_abs_ms() - g_t0_ms); }

int route_index(int r) { return (r >= 0 && r < NS_FPTB_ROUTES) ? r : NS_FPTB_ROUTE_FLAT; }
int lane_index(int l) { return (l >= 0 && l < NS_FPTB_LANES) ? l : NS_FPTB_LANE_CACHED; }

void print_line(FILE *f, const char *tag, const Rec &r)
{
	const ns_fptb_store_t &s = r.s;
	/* lane= is appended at the END (after the #1959 step-2 fields) so a step-2 parser that
	 * reads fields by position still reads the same ones.  r1 is printed as-is; r1_ok=0 (only
	 * native accesses with rA != 1) marks it UNKNOWN rather than printing a stale value. */
	fprintf(f, "%s seq=%llu t_ms=%u route=%s pc=%08x op=%08x ea=%08x pa=%s%08x bits=%016llx "
	        "tb_s=%.6f tb_now_s=%.6f base=%08x r1=%s%08x lr=%08x msr=%08x af0=%04x",
	        tag, (unsigned long long)r.seq, r.t_ms, k_route[route_index(s.route)], s.pc, s.op,
	        s.ea, s.pa_ok ? "" : "NONE:", s.pa_ok ? s.pa : 0u, (unsigned long long)s.bits,
	        (double)ns_fptb_ticks(s.bits) / NS_FPTB_TB_HZ, (double)r.tb_now / NS_FPTB_TB_HZ,
	        s.base, (g_ext && !s.r1_ok) ? "UNKNOWN:" : "", (g_ext && !s.r1_ok) ? 0u : s.r1,
	        s.lr, s.msr, (unsigned)r.af0);
	if (g_ext)
		fprintf(f, " lane=%s", k_lane[lane_index(s.lane)]);
	fputc('\n', f);
}

PcSlot *pc_slot(uint32_t pc)
{
	uint32_t h = (pc >> 2) * 2654435761u;
	for (uint32_t i = 0; i < NS_FPTB_PC_SLOTS; ++i) {
		PcSlot &s = g_pcs[(h + i) & (NS_FPTB_PC_SLOTS - 1)];
		if (s.count == 0 || s.pc == pc) {
			s.pc = pc;
			return &s;
		}
	}
	return NULL;
}

void flush_maybe(int force)
{
	if (!g_file)
		return;
	const uint64_t now = now_abs_ms();
	if (force || now - g_last_flush_ms >= 1000u) {
		fflush(g_file);
		g_last_flush_ms = now;
	}
}

/* ---- extension printers ---- */

void xpush(int kind, const ns_fptb_store_t *s, uint16_t af0)
{
	int st = 0, up = 0, x = 0;
	(void)ns_fptb_op_is_fp8(s->op, &st, &up, &x);
	XRec r;
	r.t_ms = now_rel_ms();
	r.pc = s->pc; r.lr = s->lr; r.ea = s->ea; r.base = s->base; r.bits = s->bits;
	r.af0 = af0;
	r.lane = (uint8_t)lane_index(s->lane);
	r.route = (uint8_t)route_index(s->route);
	r.ra = (uint8_t)((s->op >> 16) & 31u);
	r.flags = (uint8_t)((s->base_ok ? 1u : 0u) | (up ? 2u : 0u) | (x ? 4u : 0u));
	g_xring[kind][g_xring_n[kind]++ % NS_FPTB_XRING] = r;
}

void print_xrec(FILE *f, const char *tag, unsigned idx, int kind, const XRec &r)
{
	fprintf(f, "[FP-TBSTORE] %s #%u t_ms=%u lane=%s kind=%s pc=%08x lr=%08x base=r%u%s",
	        tag, idx, r.t_ms, k_lane[r.lane < NS_FPTB_LANES ? r.lane : 0], k_kind[kind], r.pc,
	        r.lr, (unsigned)r.ra, r.ra == 1 ? "(stack)" : "");
	if (r.flags & 1u)
		fprintf(f, " base_val=%08x", r.base);
	else
		fprintf(f, " base_val=UNKNOWN");
	fprintf(f, " form=%s%s ea=%08x bits=%016llx tb_s=%.6f af0=%04x\n",
	        (r.flags & 4u) ? "X" : "D", (r.flags & 2u) ? "U" : "", r.ea,
	        (unsigned long long)r.bits, (double)ns_fptb_ticks(r.bits) / NS_FPTB_TB_HZ,
	        (unsigned)r.af0);
}

void print_xring(FILE *f, const char *why, int kind)
{
	const uint64_t total = g_xring_n[kind];
	const unsigned n = total < NS_FPTB_XRING ? (unsigned)total : NS_FPTB_XRING;
	fprintf(f, "[FP-TBSTORE] RING kind=%s why=%s held=%u of matched_total=%llu (oldest first; "
	        "TB-shaped, any target)\n", k_kind[kind], why, n, (unsigned long long)total);
	for (unsigned k = 0; k < n; ++k)
		print_xrec(f, kind == NS_FPTB_STORE ? "W" : "L", k, kind,
		           g_xring[kind][(total - n + k) % NS_FPTB_XRING]);
}

void print_lanes(FILE *f)
{
	for (int l = 0; l < NS_FPTB_LANES; ++l) {
		const uint64_t s = g_lane_seen[l][NS_FPTB_STORE], ld = g_lane_seen[l][NS_FPTB_LOAD];
		fprintf(f, "[FP-TBSTORE] LANE %s stores_seen=%llu stores_matched=%llu loads_seen=%llu "
		        "loads_matched=%llu first_seen_t_ms=%llu witness=%s\n", k_lane[l],
		        (unsigned long long)s, (unsigned long long)g_lane_matched[l][NS_FPTB_STORE],
		        (unsigned long long)ld, (unsigned long long)g_lane_matched[l][NS_FPTB_LOAD],
		        (unsigned long long)g_lane_first_ms[l],
		        (s || ld) ? "LIVE" : "NOT-LIVE (UNMEASURED on this run, not a zero)");
	}
}

void print_capture(FILE *f, const char *why)
{
	fprintf(f, "[FP-TBSTORE] CAPTURE why=%s t_ms=%u mode=%s jit_native_sites=%llu T1=%llu"
	        "(by_pc=%llu by_dar=%llu) T2=%llu t2_arena_insns_checked=%llu t2_witness=%s "
	        "images{t1=%s t2=%s} ram_prefix=%s\n", why, now_rel_ms(),
	        g_native ? "native" : "decline", ns_fptb_jit_native_sites,
	        (unsigned long long)g_trig[NS_FPTB_T1], (unsigned long long)g_t1_by_pc,
	        (unsigned long long)g_t1_by_dar, (unsigned long long)g_trig[NS_FPTB_T2],
	        (unsigned long long)ns_fptb_t2_arena_insns,
	        ns_fptb_t2_arena_insns ? "LIVE" : "NOT-LIVE (UNMEASURED: no arena insn in do_interpret)",
	        g_image_done[NS_FPTB_T1] ? "WRITTEN" : "none",
	        g_image_done[NS_FPTB_T2] ? "WRITTEN" : "none",
	        g_prefix[0] ? g_prefix : "(unset: no trigger images)");
	print_lanes(f);
}

void print_snap(FILE *f, const char *tag, const ns_fptb_cpu_snap *s)
{
	fprintf(f, "[FP-TBSTORE] %s REGS pc=%08x lr=%08x ctr=%08x cr=%08x xer=%08x msr=%08x "
	        "srr0=%08x srr1=%08x dar=%08x dsisr=%08x\n", tag, s->pc, s->lr, s->ctr, s->cr,
	        s->xer, s->msr, s->srr0, s->srr1, s->dar, s->dsisr);
	for (int i = 0; i < 32; i += 8)
		fprintf(f, "[FP-TBSTORE] %s GPR r%-2d %08x %08x %08x %08x %08x %08x %08x %08x\n", tag, i,
		        s->gpr[i], s->gpr[i + 1], s->gpr[i + 2], s->gpr[i + 3], s->gpr[i + 4],
		        s->gpr[i + 5], s->gpr[i + 6], s->gpr[i + 7]);
	for (int i = 0; i < 32; i += 4)
		fprintf(f, "[FP-TBSTORE] %s FPR f%-2d %016llx %016llx %016llx %016llx\n", tag, i,
		        (unsigned long long)s->fpr[i], (unsigned long long)s->fpr[i + 1],
		        (unsigned long long)s->fpr[i + 2], (unsigned long long)s->fpr[i + 3]);
}

/* NS_FPTB_STACK_BYTES starting at `base` in the flat NATMEM view, 32 bytes per line.  A range
 * the host cannot read prints UNREADABLE, never zeros. */
void print_mem(FILE *f, const char *tag, const char *what, uint32_t base)
{
	fprintf(f, "[FP-TBSTORE] %s MEM %s base=%08x len=%x view=NATMEM(flat, guest physical)\n",
	        tag, what, base, NS_FPTB_STACK_BYTES);
	for (uint32_t off = 0; off < NS_FPTB_STACK_BYTES; off += 32) {
		uint8_t b[32];
		const int rc = g_ops.read_guest ? g_ops.read_guest(base + off, b, sizeof b) : -1;
		if (rc != 0) {
			fprintf(f, "[FP-TBSTORE] %s MEM +%03x %08x UNREADABLE\n", tag, off, base + off);
			continue;
		}
		fprintf(f, "[FP-TBSTORE] %s MEM +%03x %08x", tag, off, base + off);
		for (int w = 0; w < 32; w += 4)
			fprintf(f, " %02x%02x%02x%02x", b[w], b[w + 1], b[w + 2], b[w + 3]);
		fprintf(f, "\n");
	}
}

/* One synchronous image per trigger KIND (own once-guard, independent of NS_EXIT_RAMDUMP). */
void maybe_image(int trig)
{
	if (g_image_done[trig] || !g_prefix[0])
		return;
	g_image_done[trig] = 1;   /* once per kind, even if the write fails */
	if (!g_ops.write_ram_image) {
		fprintf(stderr, "[FP-TBSTORE] %s IMAGE UNSUPPORTED (no RAM image writer on this path)\n",
		        k_trig[trig]);
		return;
	}
	char path[512];
	snprintf(path, sizeof path, "%s.%s.bin", g_prefix, trig == NS_FPTB_T1 ? "t1" : "t2");
	char tag[32];
	snprintf(tag, sizeof tag, "[FP-TBSTORE] %s", k_trig[trig]);
	fprintf(stderr, "[FP-TBSTORE] %s IMAGE BEGIN path=%s t_ms=%u (synchronous; the CPU thread "
	        "stalls for the write)\n", k_trig[trig], path, now_rel_ms());
	fflush(stderr);
	g_ops.write_ram_image(path, tag);
	fprintf(stderr, "[FP-TBSTORE] %s IMAGE END t_ms=%u\n", k_trig[trig], now_rel_ms());
}

uint16_t read_af0_now(void) { return g_af0 ? g_af0() : 0xffffu; }

/* Called only while armed.  A trigger's bounded print budget: returns 0 once the kind has
 * printed NS_FPTB_TRIGGER_LOG records (later ones are counted, never printed, so a repeating
 * fault cannot turn the instrument into a log storm). */
int trigger_budget(int trig, uint64_t n)
{
	if (n <= NS_FPTB_TRIGGER_LOG)
		return 1;
	if (n == NS_FPTB_TRIGGER_LOG + 1)
		fprintf(stderr, "[FP-TBSTORE] %s further triggers counted only (see CAPTURE)\n",
		        k_trig[trig]);
	return 0;
}

} // namespace

#ifdef NS_FPTB_STANDALONE_TEST
/* The unit test links none of the hooked translation units, so it owns these definitions. */
ns_fptb_hook_fn ns_fptb_hook_ppc, ns_fptb_hook_load, ns_fptb_hook_jit;
int ns_fptb_force_interp, ns_fptb_tag_bridge;
unsigned long long ns_fptb_jit_declined, ns_fptb_jit_native_sites;
ns_fptb_dsi_fn ns_fptb_hook_dsi;
ns_fptb_fatal_fn ns_fptb_hook_fatal;
volatile uint64_t ns_fptb_lane_tag;
ns_fptb_t2_fn ns_fptb_hook_t2;
uint64_t ns_fptb_t2_arena_insns;
#endif

extern "C" const char *ns_fptb_lane_name(int lane)
{
	return lane >= 0 && lane < NS_FPTB_LANES ? k_lane[lane] : "?";
}

extern "C" void ns_fptb_note(const ns_fptb_store_t *s)
{
	if (!g_armed || !s)
		return;
	/* Extension: a LOAD feeds only the lane counters and the load ring (the step-2 route
	 * counters, PC table and stream file stay stores-only). */
	if (s->kind == NS_FPTB_LOAD) {
		if (!g_ext)
			return;
		const int l = lane_index(s->lane);
		if (g_lane_seen[l][NS_FPTB_LOAD]++ == 0 && g_lane_seen[l][NS_FPTB_STORE] == 0)
			g_lane_first_ms[l] = now_rel_ms();
		if (!ns_fptb_is_tb_double(s->bits))
			return;
		++g_lane_matched[l][NS_FPTB_LOAD];
		xpush(NS_FPTB_LOAD, s, read_af0_now());
		return;
	}
	const int route = route_index(s->route);
	/* Latch the split BEFORE counting, so a store at the instant DSErrCode already reads a bomb
	 * value counts as post-bomb (conservative for SUPPORTED, which needs a store before it). */
	uint16_t af0 = 0xffffu;
	if (g_af0) {
		af0 = g_af0();
		if (!g_bomb && ns_fptb_af0_is_bomb(af0)) {
			g_bomb = 1;
			g_bomb_value = af0;
			g_bomb_ms = now_rel_ms();
			g_bomb_seq = g_seq;
			if (g_file) {
				fprintf(g_file, "BOMB af0=%04x t_ms=%llu after_seq=%llu\n", (unsigned)af0,
				        (unsigned long long)g_bomb_ms, (unsigned long long)g_seq);
				flush_maybe(1);
			}
		}
	}
	const int pre = !g_bomb;
	if (g_n[0][route][0]++ == 0)
		g_first_consulted_ms[route] = now_rel_ms();
	if (pre)
		++g_n[0][route][1];
	int l = 0;
	if (g_ext) {
		l = lane_index(s->lane);
		if (g_lane_seen[l][NS_FPTB_STORE]++ == 0 && g_lane_seen[l][NS_FPTB_LOAD] == 0)
			g_lane_first_ms[l] = now_rel_ms();
	}
	if (!ns_fptb_is_tb_double(s->bits))
		return;
	++g_n[1][route][0];
	if (pre)
		++g_n[1][route][1];
	if (g_ext) {
		++g_lane_matched[l][NS_FPTB_STORE];
		xpush(NS_FPTB_STORE, s, af0);
	}
	const uint32_t t = now_rel_ms();
	const int low = ns_fptb_in_low(s->ea, s->pa_ok, s->pa);
	PcSlot *ps = pc_slot(s->pc);
	if (ps) {
		if (ps->count++ == 0) {
			ps->first_ea = s->ea;
			ps->first_t_ms = t;
			ps->op = s->op;
		}
		ps->last_ea = s->ea;
		ps->last_bits = s->bits;
		ps->last_t_ms = t;
		if (low)
			++ps->low;
	} else {
		++g_pc_overflow;
	}
	if (!low)
		return;
	++g_n[2][route][0];
	if (pre)
		++g_n[2][route][1];
	Rec r;
	r.s = *s;
	r.t_ms = t;
	r.af0 = af0;
	r.seq = ++g_seq;
	r.tb_now = g_tb ? g_tb() : 0;
	g_ring[g_ring_n++ % NS_FPTB_RING] = r;
	if (g_file) {
		if (g_lines < NS_FPTB_FILE_CAP) {
			print_line(g_file, "S", r);
			++g_lines;
			flush_maybe(0);
		} else {
			++g_dropped;
		}
	}
}

extern "C" void ns_fptb_dsi(uint32_t dar, uint32_t dsisr, uint32_t fault_pc,
                            const ns_fptb_cpu_snap *snap)
{
	if (!g_armed || !g_ext)
		return;
	const unsigned m = ns_fptb_t1_match(fault_pc, dar);
	if (!m)
		return;
	const uint64_t n = ++g_trig[NS_FPTB_T1];
	if (m & NS_FPTB_T1_BY_PC) ++g_t1_by_pc;
	if (m & NS_FPTB_T1_BY_DAR) ++g_t1_by_dar;
	if (!trigger_budget(NS_FPTB_T1, n))
		return;
	FILE *e = stderr;
	fprintf(e, "[FP-TBSTORE] T1 #%llu t_ms=%u fault_pc=%08x dar=%08x dsisr=%08x by=%s%s af0=%04x "
	        "image=%s\n", (unsigned long long)n, now_rel_ms(), fault_pc, dar, dsisr,
	        (m & NS_FPTB_T1_BY_PC) ? "cfm-pc" : "", (m & NS_FPTB_T1_BY_DAR)
	        ? ((m & NS_FPTB_T1_BY_PC) ? "+dar>=logical_end" : "dar>=logical_end") : "",
	        (unsigned)read_af0_now(),
	        (!g_image_done[NS_FPTB_T1] && g_prefix[0]) ? "this-trigger" : "no");
	if (snap) {
		print_snap(e, "T1", snap);
		print_mem(e, "T1", "faulting-r1", snap->gpr[1]);
	}
	print_xring(e, "T1", NS_FPTB_STORE);
	print_xring(e, "T1", NS_FPTB_LOAD);
	fflush(e);
	if (g_file)
		flush_maybe(1);
	maybe_image(NS_FPTB_T1);
	fflush(e);
}

extern "C" void ns_fptb_t2(uint32_t r24, uint32_t prev_r24, const uint32_t *hist,
                           unsigned hist_n, const ns_fptb_cpu_snap *snap)
{
	if (!g_armed || !g_ext)
		return;
	const uint64_t n = ++g_trig[NS_FPTB_T2];
	if (!trigger_budget(NS_FPTB_T2, n))
		return;
	FILE *e = stderr;
	fprintf(e, "[FP-TBSTORE] T2 #%llu t_ms=%u r24=%08x prev_r24=%08x (68k pc~r24-2) af0=%04x "
	        "image=%s\n", (unsigned long long)n, now_rel_ms(), r24, prev_r24,
	        (unsigned)read_af0_now(),
	        (!g_image_done[NS_FPTB_T2] && g_prefix[0]) ? "this-trigger" : "no");
	if (snap) {
		print_snap(e, "T2", snap);
		/* The DR emulator's 68k register map (ROM NK convention): d0-d7 = r8-r15,
		 * a0-a6 = r16-r22, a7 = r1. */
		fprintf(e, "[FP-TBSTORE] T2 68K d0-d7=%08x %08x %08x %08x %08x %08x %08x %08x "
		        "a0-a6=%08x %08x %08x %08x %08x %08x %08x a7=%08x\n",
		        snap->gpr[8], snap->gpr[9], snap->gpr[10], snap->gpr[11], snap->gpr[12],
		        snap->gpr[13], snap->gpr[14], snap->gpr[15], snap->gpr[16], snap->gpr[17],
		        snap->gpr[18], snap->gpr[19], snap->gpr[20], snap->gpr[21], snap->gpr[22],
		        snap->gpr[1]);
		print_mem(e, "T2", "a7(r1)", snap->gpr[1]);
	}
	fprintf(e, "[FP-TBSTORE] T2 R24-HIST n=%u (distinct r24 values before the transfer, oldest "
	        "first):", hist ? hist_n : 0u);
	for (unsigned i = 0; hist && i < hist_n; ++i)
		fprintf(e, " %08x", hist[i]);
	fprintf(e, "\n");
	print_xring(e, "T2", NS_FPTB_STORE);
	print_xring(e, "T2", NS_FPTB_LOAD);
	fflush(e);
	if (g_file)
		flush_maybe(1);
	maybe_image(NS_FPTB_T2);
	fflush(e);
}

extern "C" int ns_fptb_arm_explicit(const char *path, uint16_t (*af0)(void), uint64_t (*tb)(void),
                                    uint64_t (*clock_ms)(void))
{
	g_path[0] = 0;
	g_file = NULL;
	if (path && *path) {
		strncpy(g_path, path, sizeof g_path - 1);
		g_path[sizeof g_path - 1] = 0;
		g_file = fopen(g_path, "w");
		if (g_file) {
			setvbuf(g_file, NULL, _IOFBF, 1 << 16);
			fprintf(g_file, "# NS_FP_TBSTORE_WATCH stream (#1959 step 2). One S line per matched "
			        "double FP store into low; a BOMB line at the first bomb-shaped $AF0.\n");
		}
	}
	g_af0 = af0;
	g_tb = tb;
	g_clock = clock_ms;
	g_t0_ms = now_abs_ms();
	g_last_flush_ms = g_t0_ms;
	g_armed = 1;
	ns_fptb_hook_ppc = ns_fptb_note;
	ns_fptb_force_interp = 1;
	return g_path[0] && !g_file ? -1 : 1;
}

/* Arms the extension on top of an armed watch.  native: leave the JIT's double stores native
 * (clear the decline) and emit the post-access note; otherwise keep the step-2 decline.  Both
 * modes: lane tags, the load hook, rings and the T1/T2 hooks. */
extern "C" void ns_fptb_arm_ext_explicit(int native, const char *ram_prefix,
                                         const ns_fptb_host_ops *ops)
{
	g_prefix[0] = 0;
	if (ram_prefix && *ram_prefix) {
		strncpy(g_prefix, ram_prefix, sizeof g_prefix - 1);
		g_prefix[sizeof g_prefix - 1] = 0;
	}
	if (ops) g_ops = *ops; else memset(&g_ops, 0, sizeof g_ops);
	g_native = native ? 1 : 0;
	g_ext = 1;
	ns_fptb_force_interp = native ? 0 : 1;
	ns_fptb_hook_jit = native ? ns_fptb_note : 0;
	ns_fptb_tag_bridge = 1;
	ns_fptb_hook_load = ns_fptb_note;
	ns_fptb_hook_dsi = ns_fptb_dsi;
	ns_fptb_hook_t2 = ns_fptb_t2;
	ns_fptb_hook_fatal = ns_fptb_fatal_report;
}

extern "C" int ns_fptb_arm_from_env(uint16_t (*af0)(void), uint64_t (*tb)(void),
                                    const ns_fptb_host_ops *ops)
{
	const char *v = getenv("NS_FP_TBSTORE_WATCH");
	const char *mv = getenv("NS_FP_TBSTORE_MODE");
	if (!v || !*v || strcmp(v, "0") == 0) {
		fprintf(stderr, "[FP-TBSTORE] NOT-ARMED (NS_FP_TBSTORE_WATCH unset or 0)%s%s\n",
		        (mv && *mv) ? "; NS_FP_TBSTORE_MODE ignored: " : "", (mv && *mv) ? mv : "");
		return 0;
	}
	/* The mode is a sibling knob, not a reserved NS_FP_TBSTORE_WATCH value, because every
	 * value other than 1 already means "a stream-file path": a reserved word would silently
	 * change what an existing path-valued setting does, and native mode wants a file too. */
	const int native = ns_fptb_mode_parse(mv);
	if (native < 0) {
		fprintf(stderr, "[FP-TBSTORE] NOT-ARMED (unrecognised NS_FP_TBSTORE_MODE='%s'; expected "
		        "decline or native) -- refused rather than guessing a mode\n", mv);
		return 0;
	}
	const int rc = ns_fptb_arm_explicit(strcmp(v, "1") == 0 ? NULL : v, af0, tb, NULL);
	ns_fptb_arm_ext_explicit(native, getenv("NS_FP_TBSTORE_RAMDUMP"), ops);
	fprintf(stderr, "[FP-TBSTORE] ARMED low_end=%08x tb_hz=25000000 window_s=[0.5,1200] "
	        "forms=stfd,stfdu,stfdx,stfdux jit=%s af0_split=%s file=%s%s\n",
	        NS_FPTB_LOW_END, native ? "NATIVE(post-access note)" : "DECLINED(interpreted)",
	        af0 ? "on" : "OFF", g_path[0] ? g_path : "(stderr report only)",
	        rc < 0 ? " FILE-OPEN-FAILED" : "");
	fprintf(stderr, "[FP-TBSTORE] ARMED-CAPTURE mode=%s lanes=cached,interp,jit_bridge,"
	        "ijit_bridge,jit,ijit rings=store,load(last %d TB-shaped) T1=cfm-pc{%08x,%08x}"
	        "&dar>=%08x&!rom[%08x,%08x) T2=vector-progress-to-0010(after-r24<=4)"
	        " images=%s trigger_mem=%s (timing-perturbing: not "
	        "a rate arm)\n", native ? "native" : "decline", NS_FPTB_XRING, NS_FPTB_CFM_FAULT_A,
	        NS_FPTB_CFM_FAULT_B, NS_FPTB_LOGICAL_END, NS_FPTB_ROM_LO, NS_FPTB_ROM_HI,
	        g_prefix[0] ? g_prefix : "OFF",
	        (ops && ops->read_guest) ? "on" : "OFF");
#ifndef NS_FPTB_STANDALONE_TEST
	NS_EXIT_DUMP(ns_fptb_report);
#endif
	fflush(stderr);
	return 1;
}

extern "C" uint64_t ns_fptb_count(int what, int route, int pre)
{
	if (what < 0 || what > 2 || route < 0 || route >= NS_FPTB_ROUTES) return 0;
	return g_n[what][route][pre ? 1 : 0];
}
extern "C" uint64_t ns_fptb_file_lines(void) { return g_lines; }
extern "C" uint64_t ns_fptb_file_dropped(void) { return g_dropped; }

extern "C" uint32_t ns_fptb_pc_count(uint32_t pc, uint32_t *low_count)
{
	for (uint32_t i = 0; i < NS_FPTB_PC_SLOTS; ++i)
		if (g_pcs[i].count && g_pcs[i].pc == pc) {
			if (low_count) *low_count = g_pcs[i].low;
			return g_pcs[i].count;
		}
	if (low_count) *low_count = 0;
	return 0;
}

extern "C" int ns_fptb_bomb_latched(uint16_t *value, uint64_t *t_ms)
{
	if (value) *value = g_bomb_value;
	if (t_ms) *t_ms = g_bomb_ms;
	return g_bomb;
}

extern "C" uint64_t ns_fptb_lane_seen(int lane, int kind)
{
	if (lane < 0 || lane >= NS_FPTB_LANES || kind < 0 || kind >= NS_FPTB_KINDS) return 0;
	return g_lane_seen[lane][kind];
}

extern "C" uint64_t ns_fptb_lane_matched(int lane, int kind)
{
	if (lane < 0 || lane >= NS_FPTB_LANES || kind < 0 || kind >= NS_FPTB_KINDS) return 0;
	return g_lane_matched[lane][kind];
}

extern "C" unsigned ns_fptb_xring_count(int kind)
{
	if (kind < 0 || kind >= NS_FPTB_KINDS) return 0;
	return g_xring_n[kind] < NS_FPTB_XRING ? (unsigned)g_xring_n[kind] : NS_FPTB_XRING;
}

extern "C" int ns_fptb_xring_get(int kind, unsigned i, uint32_t *pc, uint32_t *ea,
                                 uint64_t *bits, int *lane, uint32_t *base, int *ra)
{
	const unsigned n = ns_fptb_xring_count(kind);
	if (i >= n) return 0;
	const XRec &r = g_xring[kind][(g_xring_n[kind] - n + i) % NS_FPTB_XRING];
	if (pc) *pc = r.pc;
	if (ea) *ea = r.ea;
	if (bits) *bits = r.bits;
	if (lane) *lane = r.lane;
	if (base) *base = r.base;
	if (ra) *ra = r.ra;
	return 1;
}

extern "C" uint64_t ns_fptb_trigger_count(int trig)
{
	return trig >= 0 && trig < NS_FPTB_TRIGGERS ? g_trig[trig] : 0;
}

extern "C" int ns_fptb_image_written(int trig)
{
	return trig >= 0 && trig < NS_FPTB_TRIGGERS ? g_image_done[trig] : 0;
}

extern "C" void ns_fptb_reset_for_test(void)
{
	if (g_file) fclose(g_file);
	g_file = NULL; g_armed = 0; g_path[0] = 0; g_af0 = 0; g_tb = 0; g_clock = 0;
	g_t0_ms = g_last_flush_ms = 0;
	memset(g_n, 0, sizeof g_n);
	memset(g_first_consulted_ms, 0, sizeof g_first_consulted_ms);
	g_bomb = 0; g_bomb_value = 0; g_bomb_ms = 0; g_bomb_seq = 0;
	g_lines = g_dropped = g_seq = g_pc_overflow = 0;
	memset(g_pcs, 0, sizeof g_pcs);
	memset(g_ring, 0, sizeof g_ring);
	g_ring_n = 0;
	g_ext = 0; g_native = 0; g_prefix[0] = 0; memset(&g_ops, 0, sizeof g_ops);
	memset(g_lane_seen, 0, sizeof g_lane_seen);
	memset(g_lane_matched, 0, sizeof g_lane_matched);
	memset(g_lane_first_ms, 0, sizeof g_lane_first_ms);
	memset(g_xring, 0, sizeof g_xring);
	memset(g_xring_n, 0, sizeof g_xring_n);
	memset(g_trig, 0, sizeof g_trig);
	g_t1_by_pc = g_t1_by_dar = 0;
	memset(g_image_done, 0, sizeof g_image_done);
	g_reported = 0;
	ns_fptb_hook_ppc = 0;
	ns_fptb_hook_load = 0;
	ns_fptb_hook_jit = 0;
	ns_fptb_hook_dsi = 0;
	ns_fptb_hook_t2 = 0;
	ns_fptb_hook_fatal = 0;
	ns_fptb_force_interp = 0;
	ns_fptb_tag_bridge = 0;
	ns_fptb_jit_declined = 0;
	ns_fptb_jit_native_sites = 0;
	ns_fptb_t2_arena_insns = 0;
	ns_fptb_lane_tag = 0;
}

extern "C" void ns_fptb_report(void)
{
	if (!g_armed)
		return;
	/* Once: the abort path (ns_fptb_fatal_report) may already have printed it, and the step-2
	 * report closes the stream file. */
	if (g_reported)
		return;
	g_reported = 1;
	FILE *e = stderr;
	fprintf(e, "[FP-TBSTORE] SUMMARY bomb_split=%s", g_af0 ? "on" : "OFF");
	if (g_bomb)
		fprintf(e, " first_bomb_af0=%04x t_ms=%llu after_seq=%llu", (unsigned)g_bomb_value,
		        (unsigned long long)g_bomb_ms, (unsigned long long)g_bomb_seq);
	else
		fprintf(e, " first_bomb_af0=NONE");
	fprintf(e, " jit_declined=%llu file_lines=%llu file_dropped=%llu file=%s pc_overflow=%llu\n",
	        ns_fptb_jit_declined, (unsigned long long)g_lines, (unsigned long long)g_dropped,
	        g_path[0] ? g_path : "none", (unsigned long long)g_pc_overflow);
	/* The native route exists only in native mode; decline mode keeps its two step-2 lines. */
	const int nroutes = (g_ext && g_native) ? NS_FPTB_ROUTES : 2;
	for (int r = 0; r < nroutes; ++r)
		fprintf(e, "[FP-TBSTORE] ROUTE %s consulted=%llu consulted_pre_bomb=%llu matched=%llu "
		        "matched_pre_bomb=%llu low=%llu low_pre_bomb=%llu first_consulted_t_ms=%llu "
		        "witness=%s\n", k_route[r],
		        (unsigned long long)g_n[0][r][0], (unsigned long long)g_n[0][r][1],
		        (unsigned long long)g_n[1][r][0], (unsigned long long)g_n[1][r][1],
		        (unsigned long long)g_n[2][r][0], (unsigned long long)g_n[2][r][1],
		        (unsigned long long)g_first_consulted_ms[r],
		        g_n[0][r][0] ? "LIVE" : "NOT-LIVE (UNMEASURED, not a zero)");
	/* PCs, highest count first (simple selection over the fixed table). */
	static uint8_t used[NS_FPTB_PC_SLOTS];
	memset(used, 0, sizeof used);
	uint32_t pcs = 0;
	for (uint32_t i = 0; i < NS_FPTB_PC_SLOTS; ++i) if (g_pcs[i].count) ++pcs;
	fprintf(e, "[FP-TBSTORE] PCS distinct=%u (top 64 by count; every PC with low>0 follows)\n", pcs);
	for (int k = 0; k < 64; ++k) {
		int best = -1;
		for (uint32_t i = 0; i < NS_FPTB_PC_SLOTS; ++i)
			if (g_pcs[i].count && !used[i] && (best < 0 || g_pcs[i].count > g_pcs[best].count))
				best = (int)i;
		if (best < 0) break;
		used[best] = 1;
		const PcSlot &s = g_pcs[best];
		fprintf(e, "[FP-TBSTORE] PC %08x op=%08x count=%u low=%u first_ea=%08x last_ea=%08x "
		        "last_bits=%016llx first_t_ms=%u last_t_ms=%u\n", s.pc, s.op, s.count, s.low,
		        s.first_ea, s.last_ea, (unsigned long long)s.last_bits, s.first_t_ms, s.last_t_ms);
	}
	for (uint32_t i = 0; i < NS_FPTB_PC_SLOTS; ++i) {
		const PcSlot &s = g_pcs[i];
		if (s.count && s.low && !used[i])
			fprintf(e, "[FP-TBSTORE] PC-LOW %08x op=%08x count=%u low=%u first_ea=%08x "
			        "last_ea=%08x last_bits=%016llx first_t_ms=%u last_t_ms=%u\n", s.pc, s.op,
			        s.count, s.low, s.first_ea, s.last_ea, (unsigned long long)s.last_bits,
			        s.first_t_ms, s.last_t_ms);
	}
	if (g_ext) {
		print_capture(e, "exit");
		print_xring(e, "exit", NS_FPTB_STORE);
		print_xring(e, "exit", NS_FPTB_LOAD);
	}
	if (g_file) {
		/* The last RING low stores again, so a capped file still ends with the stores that
		 * preceded the exit (the pre-bomb ones are in order above the BOMB line). */
		if (g_dropped) {
			const uint64_t n = g_ring_n < NS_FPTB_RING ? g_ring_n : NS_FPTB_RING;
			for (uint64_t k = 0; k < n; ++k)
				print_line(g_file, "TAIL", g_ring[(g_ring_n - n + k) % NS_FPTB_RING]);
		}
		fprintf(g_file, "END lines=%llu dropped=%llu\n", (unsigned long long)g_lines,
		        (unsigned long long)g_dropped);
		fclose(g_file);
		g_file = NULL;
		fprintf(e, "[FP-TBSTORE] WROTE path=%s lines=%llu dropped=%llu\n", g_path,
		        (unsigned long long)g_lines, (unsigned long long)g_dropped);
	}
	if (g_ext)
		fprintf(e, "[FP-TBSTORE] END\n");
	fflush(e);
}

extern "C" void ns_fptb_fatal_report(const char *site)
{
	if (!g_armed)
		return;
	fprintf(stderr, "[FP-TBSTORE] FATAL-PATH site=%s (abort follows; the atexit report will not "
	        "run)\n", site ? site : "?");
	ns_fptb_report();
}
