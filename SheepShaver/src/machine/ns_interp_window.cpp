/*
 *  ns_interp_window.cpp — fast-forward-via-JIT then interpret a window (see .h)
 *
 *  Investigation-tooling item 1 (2026-07-11). Default-OFF; parse-once; a small
 *  PENDING->OPEN->CLOSED state machine driven by (recno, pc) at each block dispatch.
 */
#include "ns_interp_window.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* A trigger is either a record-count threshold or a guest-PC hit (v-th visit). For the
 * END trigger a leading '+' makes the record threshold RELATIVE to the latched start. */
struct trig {
	int      kind;        /* 0 = none/EOF, 1 = record threshold, 2 = pc-visit */
	uint64_t recno;       /* kind 1: absolute (or relative offset if `relative`) */
	int      relative;    /* kind 1 end-trigger: recno is added to start_recno */
	uint32_t pc;          /* kind 2: target PC */
	uint32_t visit_target;/* kind 2: which visit fires (1-based) */
	uint32_t visit_seen;  /* kind 2: running count of hits so far */
};

enum { ST_PENDING = 0, ST_OPEN = 1, ST_CLOSED = 2 };

static int      g_armed = -1;   /* -1 unparsed, 0 off, 1 on */
static int      g_state = ST_PENDING;
static uint64_t g_start_recno = 0;
static struct trig g_start;
static struct trig g_end;

/* Parse "<num>" | "0x<hex>" | "pc<hex>[/<visit>]", with an optional leading '+' allowed
 * only for the END record form. Returns 1 on success. `allow_relative` enables '+'. */
static int parse_trig(const char *s, struct trig *t, int allow_relative)
{
	memset(t, 0, sizeof(*t));
	if (!s || !*s) { t->kind = 0; return 1; }   /* empty end => run to EOF */

	if (s[0] == 'p' && s[1] == 'c') {
		const char *hex = s + 2;
		char *slash = NULL;
		t->pc = (uint32_t)strtoul(hex, &slash, 16);
		t->visit_target = 1;
		if (slash && *slash == '/')
			t->visit_target = (uint32_t)strtoul(slash + 1, NULL, 10);
		if (t->visit_target == 0) t->visit_target = 1;
		t->kind = 2;
		return 1;
	}

	if (s[0] == '+') {
		if (!allow_relative) return 0;
		t->relative = 1;
		s++;
	}
	t->recno = (uint64_t)strtoull(s, NULL, 0);   /* base 0: 0x-> hex, else decimal */
	t->kind = 1;
	return 1;
}

int ns_iwindow_armed(void)
{
	if (g_armed >= 0) return g_armed;
	g_armed = 0;

	const char *env = getenv("NS_M18_INTERP_WINDOW");
	if (!env || !*env) return 0;

	char buf[128];
	strncpy(buf, env, sizeof(buf) - 1);
	buf[sizeof(buf) - 1] = 0;

	/* Separator is the FIRST '-' (absolute or pc end) or '+' (relative record end).
	 * A start of "pcHEX[/v]" or a plain (possibly 0x) number never contains '-' or '+'
	 * internally, so the first such char is unambiguously the separator. On '+' the end
	 * is a record offset relative to the latched start; on '-' the end is parsed as a
	 * full trigger (which may itself be "+N" for the same relative meaning). */
	char *start_s = buf;
	char *end_s = NULL;
	int   end_relative_shorthand = 0;
	{
		char *sep = buf;
		while (*sep && *sep != '-' && *sep != '+') sep++;
		if (*sep) {
			end_relative_shorthand = (*sep == '+');
			*sep = 0;
			end_s = sep + 1;
		}
	}

	if (!parse_trig(start_s, &g_start, 0) || g_start.kind == 0) {
		fprintf(stderr, "[IWINDOW] bad start spec '%s' — disabled\n", start_s);
		return 0;
	}
	if (!parse_trig(end_s, &g_end, 1)) {
		fprintf(stderr, "[IWINDOW] bad end spec '%s' — disabled\n", end_s ? end_s : "");
		return 0;
	}
	/* "<start>+<num>" shorthand: the num after '+' is a relative record offset. */
	if (end_relative_shorthand && g_end.kind == 1)
		g_end.relative = 1;

	g_state = ST_PENDING;
	g_armed = 1;
	fprintf(stderr, "[IWINDOW] armed: start=%s end=%s (JIT before START, force-interpreter in window%s)\n",
	        start_s, (end_s && *end_s) ? end_s : "EOF",
	        (g_end.kind == 0) ? ", no JIT resume" : ", JIT resumes after");
	return 1;
}

/* Evaluate a trigger against (recno, pc). Returns 1 if it fires now. For pc triggers the
 * visit counter advances only on a matching PC. */
static int trig_fires(struct trig *t, uint64_t recno, uint32_t pc, uint64_t base)
{
	switch (t->kind) {
	case 1: {
		uint64_t thr = t->relative ? base + t->recno : t->recno;
		return recno >= thr;
	}
	case 2:
		if (pc == t->pc) {
			t->visit_seen++;
			return t->visit_seen >= t->visit_target;
		}
		return 0;
	default:
		return 0;   /* kind 0 (EOF) never fires */
	}
}

int ns_iwindow_force_interp(uint64_t recno, uint32_t pc)
{
	if (g_armed <= 0) return 0;

	switch (g_state) {
	case ST_PENDING:
		if (trig_fires(&g_start, recno, pc, 0)) {
			g_start_recno = recno;
			g_state = ST_OPEN;
			fprintf(stderr, "[IWINDOW open] rec#%llu pc=%08x — forcing INTERPRETER until %s\n",
			        (unsigned long long)recno, pc,
			        g_end.kind == 0 ? "EOF" : "end trigger");
			fflush(stderr);
			return 1;   /* this block already interprets */
		}
		return 0;

	case ST_OPEN:
		if (trig_fires(&g_end, recno, pc, g_start_recno)) {
			g_state = ST_CLOSED;
			fprintf(stderr, "[IWINDOW close] rec#%llu pc=%08x — resuming JIT (%llu records interpreted)\n",
			        (unsigned long long)recno, pc,
			        (unsigned long long)(recno - g_start_recno));
			fflush(stderr);
			return 0;   /* window closed; this block runs JIT again */
		}
		return 1;

	default: /* ST_CLOSED */
		return 0;
	}
}

void ns_iwindow_reset_for_test(void)
{
	g_armed = -1;
	g_state = ST_PENDING;
	g_start_recno = 0;
	memset(&g_start, 0, sizeof(g_start));
	memset(&g_end, 0, sizeof(g_end));
}
