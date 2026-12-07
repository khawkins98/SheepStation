/*
 *  jit-heartbeat.hpp - Terminal (stderr) heartbeat for SheepShaver runs
 *
 *  Prints a one-line liveness + stats heartbeat to stderr (and mirrors it to the
 *  diag log file) on a decaying cadence: every 10s for the first minute of guest
 *  execution, then every 60s.  Purpose: make "is it still alive, and what is it
 *  doing?" answerable from the terminal the emulator was launched in, without
 *  tailing the diag log in a second terminal.
 *
 *  Design notes:
 *   - Header-only, no globals shared across call sites: each call site owns an
 *     hb_state.  Driven by the existing 5-second heartbeat check in ppc-cpu.cpp
 *     (10 and 60 are multiples of 5), so there are no new timers/threads and no
 *     added per-block cost.
 *   - A fully-hung dispatch loop produces NO heartbeat lines — that silence is
 *     itself the signal (same semantics as the existing file heartbeat).
 *   - RSS/CPU sampling failures degrade to "rss=? cpu=?", never break execution.
 *
 *  See docs/archive/2026-06/superpowers/specs/2026-06-03-terminal-heartbeat-design.md
 */

#ifndef JIT_HEARTBEAT_HPP
#define JIT_HEARTBEAT_HPP

#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <sys/resource.h>
#ifdef __APPLE__
#include <mach/mach.h>
#endif

/* Warning-matrix thresholds. These names are the source of truth referenced by
 * DIAGNOSTICS.md; keep the user-facing finding text aligned when changing one. */
static const double HB_RULE_WARMUP_S = 30.0;
static const double HB_RATE_SUSPECT_FRACTION = 0.5;
static const double HB_RATE_WARN_M = 0.5;
static const double HB_COMPILE_ACTIVE_RATE_M = 1.0;
static const int HB_COMPILE_SUSPECT_HBS = 2;
static const int HB_COMPILE_WARN_HBS = 5;
static const double HB_TRANS_SUSPECT_PER_S = 1e5;
static const double HB_TRANS_WARN_PER_S = 1e6;
static const uint64_t HB_OTH_WARN_DIVISOR = 100;
static const double HB_RSS_SUSPECT_FACTOR = 1.10;
static const double HB_RSS_SUSPECT_WARMUP_S = 60.0;
static const double HB_RSS_WARN_FACTOR = 2.0;
static const double HB_RSS_WARN_MB = 2048.0;
static const double HB_CPU_SUSPECT_PCT = 80.0;
static const double HB_CPU_WARN_PCT = 50.0;

/* A configured engine owns exactly its matching terminal heartbeat. JIT
 * fallback still updates interpreter counters, but must not masquerade as a
 * second active engine; keeping this truth table here makes both call sites
 * testable without a ten-second emulator run. */
static inline bool hb_engine_is_authoritative(bool heartbeat_jit_mode, bool jit_enabled)
{
	return heartbeat_jit_mode == jit_enabled;
}

/* Quiet mode is deliberately exact: a typo must preserve liveness evidence
 * instead of silently disabling it during an unattended run. */
static inline bool hb_output_enabled_from_quiet_env(const char *value)
{
	return !(value && value[0] == '1' && value[1] == '\0');
}

/* Per-call-site heartbeat state. Zero-initialize (static storage does this). */
struct hb_state {
	double   next_due;     /* next emission time; 0 = not started (first due at 10s) */
	uint64_t prev_blocks;  /* block count at last emission (for rate) */
	double   prev_t;       /* wall time at last emission (for rate) */
	double   prev_cpu_s;   /* process CPU seconds at last emission (for cpu%) */
	/* Anomaly-rule baselines (see "Warning matrix" below) */
	int      emissions;        /* HB lines emitted so far (rules need a baseline) */
	double   avg_rate_m;       /* running average block rate, M/s (EMA) */
	double   avg_cpu_pct;      /* running average host CPU %, EMA (idle-vs-starved) */
	double   prev_rate_m;      /* previous window's block rate, M/s (steady-vs-degrading) */
	double   prev_cpu_pct;     /* previous window's host CPU % (steady-vs-degrading) */
	uint32_t prev_compiled;    /* compiled count at last emission */
	int      comp_frozen_hbs;  /* consecutive HBs with compiled unchanged at high rate */
	uint64_t prev_trans;       /* transition count at last emission */
	uint64_t prev_oth;         /* OTH-region block count at last emission */
	double   first_rss_mb;     /* RSS at first emission (runaway baseline) */
	double   prev_rss_mb;      /* RSS at last emission */
};

/* Parse Linux /proc/PID/statm and convert its resident-page field to MB. Kept
 * separate so the input contract is testable on non-Linux development hosts. */
static inline double hb_rss_mb_from_statm(FILE *statm, long page_size)
{
	unsigned long resident_pages;
	if (!statm || page_size <= 0 ||
	    fscanf(statm, "%*lu %lu", &resident_pages) != 1)
		return -1;
	return resident_pages * (double)page_size / (1024.0 * 1024.0);
}

/* Current resident set size in MB, or -1 if unavailable. */
static inline double hb_rss_mb(void)
{
#ifdef __APPLE__
	mach_task_basic_info info;
	mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
	if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO,
	              (task_info_t)&info, &count) == KERN_SUCCESS)
		return info.resident_size / (1024.0 * 1024.0);
	return -1;
#elif defined(__linux__)
	FILE *statm = fopen("/proc/self/statm", "r");
	if (!statm)
		return -1;
	double rss_mb = hb_rss_mb_from_statm(statm, sysconf(_SC_PAGESIZE));
	fclose(statm);
	return rss_mb;
#else
	/* Portable fallback for hosts without a current-RSS API: ru_maxrss is a
	 * lifetime peak, so diagnostics on those hosts are explicitly conservative. */
	struct rusage ru;
	if (getrusage(RUSAGE_SELF, &ru) == 0)
		return ru.ru_maxrss / 1024.0;
	return -1;
#endif
}

/* Process CPU seconds (user+sys), or -1 if unavailable. */
static inline double hb_cpu_seconds(void)
{
	struct rusage ru;
	if (getrusage(RUSAGE_SELF, &ru) != 0)
		return -1;
	return ru.ru_utime.tv_sec + ru.ru_utime.tv_usec * 1e-6 +
	       ru.ru_stime.tv_sec + ru.ru_stime.tv_usec * 1e-6;
}

/* Format a large count compactly: 4567 -> "4567", 812345678 -> "812M", 4.1e9 -> "4.1G" */
static inline void hb_fmt_count(uint64_t v, char *buf, size_t n)
{
	if (v >= 10000000000ULL)
		snprintf(buf, n, "%.1fG", v / 1e9);
	else if (v >= 10000000ULL)
		snprintf(buf, n, "%lluM", (unsigned long long)(v / 1000000ULL));
	else
		snprintf(buf, n, "%llu", (unsigned long long)v);
}

/* Format elapsed time compactly: "30s", "2m", "75m" */
static inline void hb_fmt_time(double now, char *buf, size_t n)
{
	if (now < 120.0)
		snprintf(buf, n, "%.0fs", now);
	else
		snprintf(buf, n, "%dm", (int)(now / 60.0));
}

/*
 * Tick the heartbeat.  Call from inside the existing 5s heartbeat block.
 * Emits to stderr (always) and log_file (if non-NULL) when due; otherwise no-op.
 *
 *   st        - per-call-site state (static at the call site)
 *   log_file  - diag log FILE* or NULL
 *   jit_mode  - true: print comp= and jNK/jDR/jRAM/jARN/j2i; false: iNK/iDR/iRAM/iARN/i2j
 *   now       - seconds since run start (jit_elapsed_s())
 *   blocks    - total blocks executed by this loop
 *   compiled  - compiled block count (ignored when !jit_mode)
 *   rgn       - region counters indexed by RGN_NK/RGN_DR/RGN_RAM/RGN_OTH/RGN_ARN
 *               (size >= 5; index 3 (OTH) is read internally for the wild-PC
 *               anomaly check below and is NOT printed as a labeled field --
 *               only NK/DR/RAM/ARN are; see ppc-cpu.cpp's rgn_classify for what
 *               ARN is: the HEAVY/LLE relocated 68k-DR arena, split out of OTH
 *               so it stops masquerading as "wild PC" and jDR stops reading as
 *               "DR emulator never ran" on HEAVY boots, #324 side quest)
 *   trans     - j2i transitions (jit_mode) or i2j transitions (!jit_mode)
 *   extra     - optional preformatted suffix appended verbatim before any
 *               findings (M3a Task 4: " | exc=delivered/defEE/defDepth" on the
 *               newworld profile); NULL = no suffix (paravirtual lines unchanged)
 */
/* #2604: true when hb_tick() would print at `now`.  A caller that keeps a per-HB window
 * (the ticks= delta) must advance it only on printing passes; the call sites run every 5 s
 * but print every 10 s, then 60 s. */
static inline bool hb_due(const hb_state *st, double now)
{
	return now >= (st->next_due == 0 ? 10.0 : st->next_due);
}

static inline void hb_tick(hb_state *st, FILE *log_file, bool jit_mode, double now,
                           uint64_t blocks, uint32_t compiled,
                           const uint64_t *rgn, uint64_t trans,
                           const char *extra = NULL)
{
	if (st->next_due == 0)
		st->next_due = 10.0;
	if (now < st->next_due)
		return;

	/* Rate over the window since the last emission (or since start for the first). */
	double dt = now - st->prev_t;
	double rate_m = (dt > 0) ? (blocks - st->prev_blocks) / dt / 1e6 : 0;

	/* CPU% of one core over the same window. */
	double cpu_s = hb_cpu_seconds();
	double cpu_pct = -1;
	if (cpu_s >= 0 && st->prev_cpu_s >= 0 && dt > 0)
		cpu_pct = 100.0 * (cpu_s - st->prev_cpu_s) / dt;

	double rss = hb_rss_mb();

	/* ---- Warning matrix (canonical explanation: SheepShaver/docs/DIAGNOSTICS.md) ----
	 * Threshold values are the named HB_* constants above; the docs reference
	 * those names so the implementation has one numeric source of truth.
	 *
	 *  Deliberately NOT a rule: "same PC across heartbeats" — that is a sampling
	 *  artifact, not a hang signal. Do not add it back.
	 *
	 *  Guards: no rules on the first emission (no baseline); rules whose inputs
	 *  are unavailable (rss/cpu < 0) silently skip. */
	const char *findings[6];
	int n_findings = 0;
	int severity = 0;  /* 0 = ok, 1 = suspect, 2 = warn */
#define HB_FLAG(sev, msg) do { \
		if (n_findings < 6) findings[n_findings++] = (msg); \
		if ((sev) > severity) severity = (sev); \
	} while (0)
	if (st->emissions >= 1) {
		/* Execution rate */
		/* A LOW rate is not a collapsing one. A settled Finder desktop runs at ~0.2 M/s
		 * for as long as it is left alone, so the absolute floor alone flagged every
		 * healthy idle run: MEASURED 2026-08-23, a 9.2.1 control held at an idle desktop
		 * emitted "rate collapsed; cpu starved" NINE times while perfectly healthy, and
		 * that false positive sent an investigation chasing a phantom stall for part of a
		 * session. STEADINESS is the signal, not level: require the rate to be low AND
		 * falling by >50% against the PREVIOUS window. An EMA was tried first and was not
		 * enough -- it stays weighted by the boot rate for many emissions, so "below half
		 * the average" remained true long after the guest had settled, and the warning
		 * kept firing. Verified against the same idle control that exposed the bug.
		 * Since the jump cache (#2966, #2927 C4 stage 3b) `blocks` counts C DISPATCHES, not executed
		 * blocks: an idle guest whose arena code runs block to block can show a C-dispatch rate
		 * far below the executed-block rate.  The rule's statement is then about C dispatches; seen
		 * once on a 9.2.2 boot as the guest went idle into Shut Down after READY (rate 4.1 -> 0.2
		 * M/s, cpu 23%), a real drop.  Threshold unchanged: the finding remains true of what it
		 * measures; read `ilk_hits=`/`ilk_arena_hits=` on the same line before calling it a stall. */
		if (now > HB_RULE_WARMUP_S && rate_m < HB_RATE_WARN_M && st->emissions >= 2 &&
		    st->prev_rate_m > 0 && rate_m < HB_RATE_SUSPECT_FRACTION * st->prev_rate_m)
			HB_FLAG(2, "rate collapsed");
		else if (st->avg_rate_m > 0 &&
		         rate_m < HB_RATE_SUSPECT_FRACTION * st->avg_rate_m)
			HB_FLAG(1, "rate dropped >50%");
		/* Compile freeze (JIT mode only): same compiled blocks repeating at speed */
		if (jit_mode && rate_m > HB_COMPILE_ACTIVE_RATE_M) {
			if (compiled == st->prev_compiled) {
				st->comp_frozen_hbs++;
				if (st->comp_frozen_hbs >= HB_COMPILE_WARN_HBS)
					HB_FLAG(2, "comp frozen 5+ HBs (repeat-loop hang?)");
				else if (st->comp_frozen_hbs >= HB_COMPILE_SUSPECT_HBS)
					HB_FLAG(1, "comp frozen");
			} else
				st->comp_frozen_hbs = 0;
		}
		/* JIT<->interpreter transition thrash */
		if (dt > 0) {
			double trans_per_s = (trans - st->prev_trans) / dt;
			if (trans_per_s > HB_TRANS_WARN_PER_S)
				HB_FLAG(2, "transition thrash >1M/s");
			else if (trans_per_s > HB_TRANS_SUSPECT_PER_S)
				HB_FLAG(1, "transitions >100K/s");
		}
		/* Wild PC: execution outside RAM/ROM (OTH region). Both counters are
		 * monotonic, so compare this heartbeat window like the neighboring rate
		 * rules. Division preserves the strict >1% boundary without letting a
		 * lifetime transient latch forever or a large count overflow on *100. */
		uint64_t window_blocks = blocks - st->prev_blocks;
		uint64_t window_oth = rgn[3] - st->prev_oth;
		if (window_blocks > 0 && window_oth > window_blocks / HB_OTH_WARN_DIVISOR)
			HB_FLAG(2, "OTH-region >1% of blocks");
		else if (window_oth > 0)
			HB_FLAG(1, "OTH-region execution");
		/* Memory */
		if (rss >= 0) {
			if ((st->first_rss_mb > 0 && rss > HB_RSS_WARN_FACTOR * st->first_rss_mb) ||
			    rss > HB_RSS_WARN_MB)
				HB_FLAG(2, "RSS runaway");
			else if (now > HB_RSS_SUSPECT_WARMUP_S && st->prev_rss_mb > 0 &&
			         rss > HB_RSS_SUSPECT_FACTOR * st->prev_rss_mb)
				HB_FLAG(1, "RSS +10%");
		}
		/* CPU starvation */
		/* Same correction as the rate rule above: an idle guest yields (idlewait), so a
		 * healthy settled desktop sits at 6-14% host CPU indefinitely. Starvation is the
		 * host failing to schedule us, which shows as CPU falling away from its own recent
		 * baseline -- not as a steady low level. */
		if (now > HB_RULE_WARMUP_S && cpu_pct >= 0) {
			const bool cpu_falling = st->emissions >= 2 && st->prev_cpu_pct > 0 &&
			                         cpu_pct < HB_RATE_SUSPECT_FRACTION * st->prev_cpu_pct;
			if (cpu_pct < HB_CPU_WARN_PCT && cpu_falling)
				HB_FLAG(2, "cpu starved");
			else if (cpu_pct < HB_CPU_SUSPECT_PCT && cpu_falling)
				HB_FLAG(1, "cpu low");
		}
	}
#undef HB_FLAG

	char tbuf[24], bbuf[24], r0[24], r1[24], r2[24], r4[24], trbuf[24];
	hb_fmt_time(now, tbuf, sizeof tbuf);
	hb_fmt_count(blocks, bbuf, sizeof bbuf);
	hb_fmt_count(rgn[0], r0, sizeof r0);   /* RGN_NK  */
	hb_fmt_count(rgn[1], r1, sizeof r1);   /* RGN_DR  */
	hb_fmt_count(rgn[2], r2, sizeof r2);   /* RGN_RAM */
	hb_fmt_count(rgn[4], r4, sizeof r4);   /* RGN_ARN (HEAVY relocated DR arena; #324) */
	hb_fmt_count(trans, trbuf, sizeof trbuf);

	char rssbuf[24], cpubuf[24];
	if (rss >= 0) snprintf(rssbuf, sizeof rssbuf, "%.0fMB", rss);
	else          snprintf(rssbuf, sizeof rssbuf, "?");
	if (cpu_pct >= 0) snprintf(cpubuf, sizeof cpubuf, "%.0f%%", cpu_pct);
	else              snprintf(cpubuf, sizeof cpubuf, "?");

	char line[768];   /* #2604: room for the ata= and ticks= suffixes */
	int len;
	if (jit_mode)
		len = snprintf(line, sizeof line,
		         "[HB %s] blocks=%s (%.1fM/s) comp=%u | jNK=%s jDR=%s jRAM=%s jARN=%s j2i=%s | rss=%s cpu=%s",
		         tbuf, bbuf, rate_m, compiled, r0, r1, r2, r4, trbuf, rssbuf, cpubuf);
	else
		len = snprintf(line, sizeof line,
		         "[HB %s] blocks=%s (%.1fM/s) interp | iNK=%s iDR=%s iRAM=%s iARN=%s i2j=%s | rss=%s cpu=%s",
		         tbuf, bbuf, rate_m, r0, r1, r2, r4, trbuf, rssbuf, cpubuf);

	/* Optional caller-supplied suffix (e.g. M3a [EXC] counters) before findings. */
	if (extra && extra[0] && len > 0 && (size_t)len < sizeof line)
		len += snprintf(line + len, sizeof line - len, "%s", extra);

	/* Append findings: "[WARN: a; b]" / "[SUSPECT: a]".  Plain text — color is
	 * applied only around the stderr copy, never stored in the line itself. */
	if (severity > 0 && len > 0 && (size_t)len < sizeof line) {
		len += snprintf(line + len, sizeof line - len, "  [%s: ",
		                severity == 2 ? "WARN" : "SUSPECT");
		for (int i = 0; i < n_findings && len > 0 && (size_t)len < sizeof line; i++)
			len += snprintf(line + len, sizeof line - len, "%s%s",
			                i ? "; " : "", findings[i]);
		if (len > 0 && (size_t)len < sizeof line)
			len += snprintf(line + len, sizeof line - len, "]");
	}

	/* stderr: ANSI color (yellow=suspect, red=warn) only when it's a real terminal */
	if (severity > 0 && isatty(fileno(stderr)))
		fprintf(stderr, "%s%s\033[0m\n", severity == 2 ? "\033[31m" : "\033[33m", line);
	else
		fprintf(stderr, "%s\n", line);
	if (log_file) {
		fprintf(log_file, "%s\n", line);
		fflush(log_file);
	}

	/* Advance: 10s steps for the first minute, then 60s steps, with catch-up so a
	 * debugger pause doesn't cause a burst of lines. */
	st->next_due += (st->next_due < 60.0) ? 10.0 : 60.0;
	while (st->next_due <= now)
		st->next_due += 60.0;

	/* Update baselines for the next emission's rules. */
	st->prev_blocks = blocks;
	st->prev_t = now;
	st->prev_cpu_s = cpu_s;
	st->avg_rate_m = (st->emissions == 0) ? rate_m
	                 : 0.7 * st->avg_rate_m + 0.3 * rate_m;
	if (cpu_pct >= 0) {
		st->avg_cpu_pct = (st->emissions == 0) ? cpu_pct
		                  : 0.7 * st->avg_cpu_pct + 0.3 * cpu_pct;
		st->prev_cpu_pct = cpu_pct;
	}
	st->prev_rate_m = rate_m;
	st->prev_compiled = compiled;
	st->prev_trans = trans;
	st->prev_oth = rgn[3];
	if (st->emissions == 0 && rss >= 0)
		st->first_rss_mb = rss;
	if (rss >= 0)
		st->prev_rss_mb = rss;
	st->emissions++;
}

#endif /* JIT_HEARTBEAT_HPP */
