/*
 *  ns_time_mode.h -- NS_TIME_MODE presets for the guest-time switches (#2036).
 *
 *  WHY (technical): guest time is steered by about eight independent switches (NS_GUEST_CLOCK,
 *  NS_VIRT_TICK/TB/CLOCK/EVENTS, NS_RTC_CLOCK, ...). Every combination is a configuration
 *  somebody has to test, and #2023 already shipped a composition bug. Plain terms: name the
 *  supported configurations, so a recipe says "deterministic" instead of five env vars that can
 *  drift apart.
 *
 *  PRESETS (applied at the very top of main(), before anything reads these variables):
 *    deterministic  NS_VIRT_TICK=icount NS_VIRT_TB=icount NS_VIRT_CLOCK=icount
 *                   NS_VIRT_EVENTS=cpu NS_RTC_CLOCK=vm   (guest time follows guest work;
 *                   NS_GUEST_CLOCK then resolves to host by the existing determinism rule)
 *    host           NS_GUEST_CLOCK=host                  (opt out of the default clamp)
 *    clamp          no change: the default since #2073, spelled out for recipes
 *  A preset only fills variables that are UNSET (absent or empty, the rule every switch parser
 *  already uses), so an explicit non-empty variable is an expert override.
 *  An override that contradicts the preset prints "[TIME-MODE] UNSUPPORTED combination"; so does
 *  a partial icount family with no preset, and so does a non-host NS_GUEST_CLOCK under
 *  "deterministic" (the preset never sets that switch, but relies on it resolving to host). An unknown NS_TIME_MODE is fatal (exit 2), like the
 *  individual switches, rather than a silent default.
 *
 *  WHAT IT DOES NOT ESTABLISH: that "deterministic" IS deterministic on a given arm (the
 *  determinism diff measures that), or anything about NS_ICOUNT_EXACT / NS_THREAD_QOS, which
 *  stay independent.
 */
#ifndef NS_TIME_MODE_H
#define NS_TIME_MODE_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

struct NsTimeModeVar { const char *name, *value; };

static const NsTimeModeVar ns_time_mode_deterministic_vars[] = {
	{"NS_VIRT_TICK", "icount"}, {"NS_VIRT_TB", "icount"}, {"NS_VIRT_CLOCK", "icount"},
	{"NS_VIRT_EVENTS", "cpu"}, {"NS_RTC_CLOCK", "vm"},
};
static const NsTimeModeVar ns_time_mode_host_vars[] = { {"NS_GUEST_CLOCK", "host"} };

enum NsTimeModeResult { NS_TIME_MODE_NONE, NS_TIME_MODE_APPLIED, NS_TIME_MODE_INVALID };

/* The icount family whose partial use (no preset) is flagged. */
static const char *const ns_time_mode_icount_family[] = {
	"NS_VIRT_TICK", "NS_VIRT_TB", "NS_VIRT_CLOCK", "NS_VIRT_EVENTS",
};

static inline bool ns_time_mode_set_on(const char *v)
{
	return v && *v && strcmp(v, "0") != 0 && strcmp(v, "off") != 0;
}

/* The process-environment setter main() passes to ns_time_mode_apply(). It fills a variable
 * that is absent OR empty, matching apply()'s own `!cur || !*cur` test for "unset".
 * WHY (technical): setenv(n, v, 0) leaves an existing empty variable untouched, so the receipt
 * printed NS_VIRT_TB=icount(preset) while the variable stayed "", every switch parser read ""
 * as unset, and NS_VIRT_CLOCK=icount then exited 2 demanding NS_VIRT_TB=icount. Plain terms: a
 * stray `NS_VIRT_TB=` from a wrapper silently cancelled the preset while the log said it was
 * applied. This does NOT change the expert-override rule: a non-empty value is never replaced. */
static inline void ns_time_mode_setenv_if_unset(const char *n, const char *v)
{
	const char *cur = getenv(n);
	if (!cur || !*cur)
		setenv(n, v, 1);
}

/* get(name) -> const char* or NULL; set(name, value) sets an unset (absent or empty) variable. Receipts to `out`. */
template <class Get, class Set>
NsTimeModeResult ns_time_mode_apply(Get get, Set set, FILE *out)
{
	const char *mode = get("NS_TIME_MODE");
	if (!mode || !*mode) {
		unsigned on = 0, n = sizeof(ns_time_mode_icount_family) / sizeof(*ns_time_mode_icount_family);
		for (unsigned i = 0; i < n; i++)
			on += ns_time_mode_set_on(get(ns_time_mode_icount_family[i])) ? 1 : 0;
		if (on > 0 && on < n)
			fprintf(out, "[TIME-MODE] UNSUPPORTED combination: %u of %u icount-family switches set "
			        "without a preset; NS_TIME_MODE=deterministic is the supported form (#2036)\n", on, n);
		return NS_TIME_MODE_NONE;
	}
	const NsTimeModeVar *vars = NULL;
	unsigned count = 0;
	if (strcmp(mode, "deterministic") == 0) {
		vars = ns_time_mode_deterministic_vars;
		count = sizeof(ns_time_mode_deterministic_vars) / sizeof(*vars);
	} else if (strcmp(mode, "host") == 0) {
		vars = ns_time_mode_host_vars;
		count = sizeof(ns_time_mode_host_vars) / sizeof(*vars);
	} else if (strcmp(mode, "clamp") != 0) {
		fprintf(out, "[TIME-MODE] FATAL NS_TIME_MODE=%s is not recognised "
		        "(deterministic | host | clamp) -- refusing to guess\n", mode);
		return NS_TIME_MODE_INVALID;
	}
	fprintf(out, "[TIME-MODE] preset=%s", mode);
	for (unsigned i = 0; i < count; i++) {
		const char *cur = get(vars[i].name);
		if (!cur || !*cur) {
			set(vars[i].name, vars[i].value);
			fprintf(out, " %s=%s(preset)", vars[i].name, vars[i].value);
		} else {
			fprintf(out, " %s=%s(env)", vars[i].name, cur);
		}
	}
	fprintf(out, "\n");
	for (unsigned i = 0; i < count; i++) {
		const char *cur = get(vars[i].name);
		if (cur && strcmp(cur, vars[i].value) != 0)
			fprintf(out, "[TIME-MODE] UNSUPPORTED combination: %s=%s overrides preset %s's %s=%s\n",
			        vars[i].name, cur, mode, vars[i].name, vars[i].value);
	}
	/* deterministic never SETS NS_GUEST_CLOCK: unset resolves to host under icount (the
	 * determinism rule above). WHY (technical): an explicit cpu/work/clamp is not in the var list,
	 * so the override loop above stayed silent, and NS_VIRT_CLOCK=icount later exits 2 because
	 * both replace VirtClock's now_ns. Plain terms: the receipt looked clean right up to the
	 * fatal. Same opt-out spellings as GuestClockParseMode (guest_clock.cpp); a value it rejects
	 * as invalid is flagged here too and still exits 2 in its own init. Banner only: this does
	 * NOT refuse, because NS_VIRT_CLOCK may itself have been overridden off. */
	if (vars == ns_time_mode_deterministic_vars) {
		const char *gc = get("NS_GUEST_CLOCK");
		if (gc && *gc && strcasecmp(gc, "host") != 0 && strcmp(gc, "0") != 0 &&
		    strcasecmp(gc, "off") != 0 && strcasecmp(gc, "false") != 0 && strcasecmp(gc, "no") != 0)
			fprintf(out, "[TIME-MODE] UNSUPPORTED combination: NS_GUEST_CLOCK=%s overrides preset "
			        "deterministic's host guest clock (NS_VIRT_CLOCK=icount refuses it at startup)\n", gc);
	}
	return NS_TIME_MODE_APPLIED;
}

#endif
