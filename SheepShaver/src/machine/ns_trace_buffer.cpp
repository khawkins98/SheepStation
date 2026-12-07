/*
 *  ns_trace_buffer.cpp — VBL-safe in-memory trace ring (see ns_trace_buffer.h)
 *
 *  Investigation-tooling item 2 (2026-07-11). Default-OFF / no-op until the first
 *  append; lock-free append via an atomic write index; atexit or on-fill drain.
 */
#include "ns_trace_buffer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Each slot is a fixed-width line. A parallel `chan` tag array keeps the prefix out
 * of the line body so the format string never has to carry it. */
struct tb_slot {
	char chan[16];
	char line[NS_TRACEBUF_LINE_MAX];
};

static tb_slot   *g_ring     = NULL;
static uint32_t   g_cap      = 0;      /* power of two, == number of slots */
static uint32_t   g_mask     = 0;
static int        g_mode_drain = 0;    /* 0 = ring (keep tail), 1 = drain-on-fill */
static int        g_init_done = 0;     /* config latch */
static int        g_atexit_reg = 0;

/* Monotonic write counter (never wraps in practice at 64-bit). The live slot is
 * (idx & mask); total appended == g_widx; dropped == max(0, g_widx - g_cap) in ring
 * mode. Atomic so a drain-thread flush cannot tear the index. */
static volatile uint64_t g_widx = 0;

/* Guards the drain-mode auto-flush so only one appender flushes at a fill boundary. */
static volatile int g_draining = 0;

static uint32_t round_up_pow2(uint32_t v)
{
	if (v < 1024) v = 1024;
	if (v > (4u * 1024u * 1024u)) v = 4u * 1024u * 1024u;
	uint32_t p = 1;
	while (p < v) p <<= 1;
	return p;
}

// The production registry overrides this narrow weak fallback. Unlike a weak
// undefined import, a real fallback also links standalone on Darwin. No emulator
// dependency is introduced into the ring, and no registrar runs on append paths
// after the first successful buffer initialization.
extern "C" __attribute__((weak,noinline)) int ns_tracebuf_register_exit(void (*fn)(void))
{
    return atexit(fn);
}

static void ns_tracebuf_exit_flush(void)
{
    // Normal/term/fatal exit may converge after an explicit flush. Do not emit
    // duplicate empty reports or allocate/arm a buffer from the rescue path.
    if (ns_tracebuf_active()) ns_tracebuf_flush();
}

static void tb_register_exit(void)
{
    if (g_atexit_reg) return;
    g_atexit_reg = 1;
    ns_tracebuf_register_exit(ns_tracebuf_exit_flush);
}

static void tb_config_once(void)
{
	if (g_init_done) return;
	g_init_done = 1;

	uint32_t lines = 65536;
	const char *e = getenv("NS_M18_TRACEBUF_LINES");
	if (e && *e) {
		unsigned long v = strtoul(e, NULL, 0);
		if (v) lines = (uint32_t)v;
	}
	g_cap  = round_up_pow2(lines);
	g_mask = g_cap - 1;

	const char *m = getenv("NS_M18_TRACEBUF_MODE");
	g_mode_drain = (m && strcmp(m, "drain") == 0) ? 1 : 0;

	g_ring = (tb_slot *)calloc(g_cap, sizeof(tb_slot));
	if (!g_ring) {
		/* Allocation failed — disable rather than crash the boot. */
		g_cap = 0; g_mask = 0;
		fprintf(stderr, "[TRACEBUF] alloc of %u slots failed — tracing disabled\n", lines);
		return;
	}

    /* Register once on actual use. The named production entry opts this bounded
     * copied trace into the controlled CPU-fatal registry; the old bare atexit
     * entry was deliberately ineligible and lost the entire tail on abort.
     * Late registration still precedes DUMP-DONE in libc LIFO on the term path.
     * This does not claim async-signal safety or run generic cleanup. */
    tb_register_exit();
}

/* Drain [lo, hi) monotonic indices to stderr. Caller owns ordering. */
static void tb_drain_range(uint64_t lo, uint64_t hi)
{
	for (uint64_t i = lo; i < hi; i++) {
		const tb_slot *s = &g_ring[i & g_mask];
		fprintf(stderr, "[%s] %s\n", s->chan, s->line);
	}
}

void ns_tracebuf_vprintf(const char *chan, const char *fmt, va_list ap)
{
	tb_config_once();
	if (!g_ring) return;

	/* Reserve a slot. Atomic post-increment gives this appender a unique index. */
	uint64_t my = __atomic_fetch_add(&g_widx, 1, __ATOMIC_RELAXED);
	tb_slot *s = &g_ring[my & g_mask];

	if (chan) { strncpy(s->chan, chan, sizeof(s->chan) - 1); s->chan[sizeof(s->chan) - 1] = 0; }
	else      { s->chan[0] = 0; }
	vsnprintf(s->line, sizeof(s->line), fmt, ap);

	/* drain mode: when this append lands on the LAST slot of a fill window, flush the
	 * whole window once. (my+1) % cap == 0 marks the boundary. Single-flusher guard so
	 * only the boundary appender drains; concurrent appends past the boundary land in
	 * the next window. */
	if (g_mode_drain && ((my + 1) & (uint64_t)g_mask) == 0) {
		if (__atomic_exchange_n(&g_draining, 1, __ATOMIC_ACQ_REL) == 0) {
			uint64_t hi = my + 1;
			uint64_t lo = (hi >= g_cap) ? (hi - g_cap) : 0;
			fprintf(stderr, "[TRACEBUF] drain window [%llu..%llu) (%u lines)\n",
			        (unsigned long long)lo, (unsigned long long)hi, g_cap);
			tb_drain_range(lo, hi);
			fflush(stderr);
			__atomic_store_n(&g_draining, 0, __ATOMIC_RELEASE);
		}
	}
}

void ns_tracebuf_printf(const char *chan, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	ns_tracebuf_vprintf(chan, fmt, ap);
	va_end(ap);
}

void ns_tracebuf_flush(void)
{
	if (!g_ring) return;
	uint64_t total = g_widx;
	uint64_t retained = (total < g_cap) ? total : g_cap;
	uint64_t lo = total - retained;
	uint64_t dropped = total - retained;
	fprintf(stderr, "[TRACEBUF] flush: %llu line(s) appended, %llu retained (cap %u), %llu dropped%s\n",
	        (unsigned long long)total, (unsigned long long)retained, g_cap,
	        (unsigned long long)dropped, g_mode_drain ? " [drain-mode: earlier windows already flushed]" : "");
	tb_drain_range(lo, total);
	fprintf(stderr, "[TRACEBUF] flush end\n");
	fflush(stderr);
	/* Reset the cursor so a second flush (e.g. manual + atexit) does not re-print. */
	g_widx = 0;
}

void ns_tracebuf_init(void)
{
	/* Explicit early registration (optional — tb_config_once auto-registers on first
	 * append). Registering with no prior append still allocates the ring per env. */
	tb_config_once();
    if (g_ring) tb_register_exit();
}

int ns_tracebuf_active(void)
{
	return (g_ring != NULL && g_widx != 0) ? 1 : 0;
}

void ns_tracebuf_reset_for_test(void)
{
	if (g_ring) { free(g_ring); g_ring = NULL; }
	g_cap = 0; g_mask = 0; g_mode_drain = 0;
	g_init_done = 0; g_widx = 0; g_draining = 0;
	/* g_atexit_reg intentionally NOT reset: atexit registration is process-global. */
}
