/*
 *  ns_exit_dumps.cpp -- the exit-dump interposer and census.
 *
 *  Rationale, the defect it fixes, and the receipt contract: see
 *  SheepShaver/src/include/ns_exit_dumps.h. Read that first; this file is the mechanism.
 *
 *  IMPLEMENTATION CONSTRAINTS (all load-bearing):
 *
 *   1. NO DYNAMIC INITIALISERS. The first caller of our atexit() is a static-init
 *      registration in another TU, and C++ gives no ordering guarantee between TUs. So
 *      every piece of state here is POD with a constant initialiser (zero/NULL), which
 *      the loader has in place before any constructor runs.
 *
 *   2. NO ALLOCATION, NO LOCKS BEYOND AN ATOMIC. Registration happens during static init
 *      and, for hot-path instruments, from inside guest dispatch. A fixed table and a
 *      relaxed atomic index keep it allocation-free and re-entrancy-safe enough; the
 *      table is deliberately oversized rather than growable.
 *
 *   3. FORWARD TO THE REAL atexit. Normal (main-thread, non-drain) exits must behave
 *      EXACTLY as before this file existed: libc runs the whole chain, LIFO, and we run
 *      nothing ourselves. Manual rescue is confined to imminent _exit() or controlled
 *      CPU-thread abort(), which would otherwise discard the registered reports.
 *
 *   4. NEVER RUN A HANDLER TWICE. A handler we rescue is marked, and rescue only happens
 *      on a path that is about to _exit()/abort() -- libc never gets a second go at it.
 *
 *  WHAT THIS DELIBERATELY DOES NOT RESCUE: SDL_Quit. SDL registers it from inside the SDL
 *  dylib, whose internal atexit call binds to libc, not to us -- so it is not in our
 *  table and the bypass keeps skipping it, which is the entire reason the bypass exists
 *  (main-thread-only Cocoa teardown, #481). That is not an accident of this design; it is
 *  the property that lets the design be safe.
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#ifndef NS_EXIT_DUMPS_NO_DLADDR
#include <dlfcn.h>

extern "C" {
extern void *__dso_handle __attribute__((weak));
}
#endif

#include "ns_exit_dumps.h"

/* Oversized on purpose (see constraint 2). The tree has ~180 atexit call sites, most
 * one-shot-guarded, so the live count is far below this; the cap exists so that an
 * unexpected registration storm is REPORTED rather than silently truncated. */
#define NS_EXIT_DUMP_MAX 512
#define NS_EXIT_DUMP_EXPECT_MAX 64

namespace {

struct Entry {
	void (*fn)(void);
	const char *name;   /* NULL until NSExitDumpRegisterNamed or dladdr supplies one */
	int ran_by_us;
	int explicit_dump; /* only RegisterNamed opts into controlled CPU fatal rescue */
	int no_rescue;      /* 1 = census it, never run it (see rescue_is_safe) */
	const char *no_rescue_why;
};

/* Constant-initialised POD only -- see constraint 1. */
Entry g_tab[NS_EXIT_DUMP_MAX];
int   g_count      = 0;
int   g_overflow   = 0;
int   g_barrier    = -1;   /* -1 = never set; see the receipt's barrier=UNSET */
int   g_rescued    = 0;
int   g_no_rescue  = 0;
int   g_in_fatal_rescue = 0;

/* Expectations are an opt-in table. Bare atexit() calls are still censusable and
 * rescuable, but dladdr() only gives them a display hint, not an exact identity. */
struct Expected {
	const char *name;
	void (*fn)(void);
};
Expected g_expected[NS_EXIT_DUMP_EXPECT_MAX];
int      g_expected_count = 0;
int      g_expected_overflow = 0;

typedef int (*atexit_fn_t)(void (*)(void));
typedef int (*cxa_atexit_fn_t)(void (*)(void *), void *, void *);
atexit_fn_t     g_real_atexit = 0;
cxa_atexit_fn_t g_real_cxa_atexit = 0;
int             g_real_atexit_resolved = 0;
int             g_real_atexit_missing  = 0;

#ifndef NS_EXIT_DUMPS_NO_DLADDR
static void cxa_atexit_trampoline(void *arg)
{
	if (arg) {
		__extension__ typedef void (*fn_t)(void);
		fn_t fn = __extension__ reinterpret_cast<fn_t>(arg);
		fn();
	}
}
#endif

int forward_atexit(void (*fn)(void))
{
	if (!g_real_atexit_resolved) {
		g_real_atexit_resolved = 1;
#ifndef NS_EXIT_DUMPS_NO_DLADDR
		g_real_atexit = __extension__ (atexit_fn_t)dlsym(RTLD_NEXT, "atexit");
		if (!g_real_atexit) {
			/* Linux glibc puts atexit in libc_nonshared.a rather than exporting it
			 * from libc.so.6, so fall back to __cxa_atexit with a typed trampoline. */
			g_real_cxa_atexit = __extension__ (cxa_atexit_fn_t)dlsym(RTLD_NEXT, "__cxa_atexit");
		}
#endif
		if (!g_real_atexit && !g_real_cxa_atexit) {
			/* Loud, not silent: without a forward target every NORMAL exit would lose
			 * its dumps, which is the very failure this file exists to remove. */
			g_real_atexit_missing = 1;
			fprintf(stderr, "[DUMP-REGISTRY] FATAL-INSTRUMENT: dlsym(RTLD_NEXT, \"atexit\") "
			        "and \"__cxa_atexit\" failed -- exit dumps are recorded but NOT "
			        "forwarded to libc; only the _exit() bypass path will run them\n");
			fflush(stderr);
		}
	}
	if (g_real_atexit)
		return g_real_atexit(fn);
#ifndef NS_EXIT_DUMPS_NO_DLADDR
	if (g_real_cxa_atexit) {
		if (!fn)
			return -1;
		static_assert(sizeof(void *) == sizeof(void (*)(void)),
		              "POSIX function pointer must fit in void *");
		void *const dso = &__dso_handle ? static_cast<void *>(&__dso_handle) : NULL;
		return g_real_cxa_atexit(cxa_atexit_trampoline, __extension__ (void *)fn, dso);
	}
#endif
	return 0;   /* recorded; the bypass path will still run it */
}

/* Best-effort symbolisation. dladdr resolves exported symbols; file-static functions and
 * lambdas typically resolve to the nearest preceding exported symbol or to nothing, so a
 * name from here is a HINT. Explicitly-named registrations (NS_EXIT_DUMP) are exact, and
 * that is why the macro exists. */
const char *symbolise(void (*fn)(void), char *buf, size_t buflen)
{
#ifndef NS_EXIT_DUMPS_NO_DLADDR
	Dl_info info;
	memset(&info, 0, sizeof info);
	if (dladdr((void *)fn, &info) && info.dli_sname) {
		if (info.dli_saddr == (void *)fn)
			snprintf(buf, buflen, "%s", info.dli_sname);
		else
			snprintf(buf, buflen, "%s+0x%lx?", info.dli_sname,
			         (unsigned long)((char *)fn - (char *)info.dli_saddr));
		return buf;
	}
#endif
	snprintf(buf, buflen, "<unsymbolised %p>", (void *)fn);
	return buf;
}

/* An address guaranteed to be in THIS image; addr_is_ours compares against it. */
void record_marker(void) { }

/* Is this handler's CODE inside the emulator executable itself?
 *
 * This is the structural guard that keeps the rescue safe, and it is not a detail. The
 * one handler the _exit() bypass MUST keep skipping is SDL_Quit, whose Cocoa window
 * teardown is main-thread-only and TRAPS from the drain thread (#481) -- and SDL_Quit's
 * code lives in the SDL dylib. Anything registered by, or living in, a foreign image is
 * not ours to run by hand on an exit path libc was never going to reach: we cannot know
 * its thread affinity. So the rescue set is "our own code", determined by comparing the
 * handler's mach-o image base against this file's own, rather than by an allowlist
 * somebody has to remember to update.
 *
 * Returns 1 = ours (rescuable), 0 = foreign (census only). Fails CLOSED: if dladdr
 * cannot answer, the handler is treated as foreign and reported, never run silently. */
int addr_is_ours(void (*fn)(void))
{
#ifndef NS_EXIT_DUMPS_NO_DLADDR
	Dl_info self, other;
	memset(&self, 0, sizeof self);
	memset(&other, 0, sizeof other);
	if (!dladdr((void *)&record_marker, &self) || !self.dli_fbase)
		return 0;
	if (!dladdr((void *)fn, &other) || !other.dli_fbase)
		return 0;
	return self.dli_fbase == other.dli_fbase;
#else
	(void)fn;
	return 1;
#endif
}

int record(const char *name, void (*fn)(void))
{
	if (!fn)
		return -1;
	if (g_count >= NS_EXIT_DUMP_MAX) {
		if (g_overflow == 0) {
			fprintf(stderr, "[DUMP-REGISTRY] OVERFLOW: more than %d atexit registrations; "
			        "further ones are UNTRACKED and will be discarded by the _exit() bypass "
			        "-- raise NS_EXIT_DUMP_MAX\n", NS_EXIT_DUMP_MAX);
			fflush(stderr);
		}
		g_overflow++;
		return -1;
	}
	g_tab[g_count].fn   = fn;
	g_tab[g_count].name = name;
	g_tab[g_count].ran_by_us = 0;
	g_tab[g_count].explicit_dump = name != 0;
	g_tab[g_count].no_rescue = addr_is_ours(fn) ? 0 : 1;
	g_tab[g_count].no_rescue_why = g_tab[g_count].no_rescue ? "foreign-image" : 0;
	if (g_tab[g_count].no_rescue)
		g_no_rescue++;
	g_count++;
	return 0;
}

int expected_is_registered(const Expected &expected)
{
	/* The expectation contract covers only the pre-barrier prefix. That prefix is
	 * complete before the tick/drain threads can race the census; a late registration
	 * remains a normal exit handler, but cannot retrospectively certify this receipt. */
	const int count = g_barrier < 0 ? g_count : g_barrier;
	for (int i = 0; i < count; i++)
		if (g_tab[i].fn == expected.fn && g_tab[i].name &&
		    strcmp(g_tab[i].name, expected.name) == 0)
			return 1;
	return 0;
}

int expected_missing_count(void)
{
	/* A table overflow means an exact registration may have reached libc without a
	 * registry entry. Never turn that incomplete evidence into a named absence. */
	if (g_overflow || g_expected_overflow)
		return -1;
	int missing = 0;
	for (int i = 0; i < g_expected_count; i++)
		if (!expected_is_registered(g_expected[i]))
			missing++;
	return missing;
}

} // namespace

/* ---- the interposer -------------------------------------------------------------- */

extern "C" int atexit(void (*fn)(void))
{
	record(0, fn);
	return forward_atexit(fn);
}

/* ---- public API ------------------------------------------------------------------ */

extern "C" int NSExitDumpRegisterNamed(const char *name, void (*fn)(void))
{
	if (!fn)
		return -1;
	const int idx = g_count;
	record(name, fn);
	/* record() may have named entry idx; forward WITHOUT re-recording. */
	if (idx < g_count && g_tab[idx].fn == fn)
		g_tab[idx].name = name;
	return forward_atexit(fn);
}

// Strong counterpart of the standalone trace ring's weak libc fallback. The
// bounded copied buffer is an explicit diagnostic, so controlled CPU-fatal
// rescue may drain it; bare atexit and generic teardown stay ineligible.
extern "C" int ns_tracebuf_register_exit(void (*fn)(void))
{
    return NSExitDumpRegisterNamed("ns_tracebuf_exit_flush", fn);
}

extern "C" int NSExitDumpExpectNamed(const char *name, void (*fn)(void))
{
	if (!name || !*name || !fn)
		return -1;
	if (g_barrier >= 0) {
		fprintf(stderr, "[DUMP-REGISTRY] EXPECT-REJECTED %s: barrier already set; "
		        "expectation/registration must precede it\n", name);
		fflush(stderr);
		return -1;
	}
	for (int i = 0; i < g_expected_count; i++)
		if (g_expected[i].fn == fn && strcmp(g_expected[i].name, name) == 0)
			return 0; /* one missing printer is one fact, not N duplicate rows */
	if (g_expected_count >= NS_EXIT_DUMP_EXPECT_MAX) {
		if (g_expected_overflow++ == 0) {
			fprintf(stderr, "[DUMP-REGISTRY] EXPECT-OVERFLOW: more than %d exact "
			        "exit-printer expectations; further names are UNTRACKED -- "
			        "raise NS_EXIT_DUMP_EXPECT_MAX\n", NS_EXIT_DUMP_EXPECT_MAX);
			fflush(stderr);
		}
		return -1;
	}
	g_expected[g_expected_count].name = name;
	g_expected[g_expected_count].fn = fn;
	g_expected_count++;
	return 0;
}

extern "C" int NSExitDumpRegisterNoRescue(const char *name, const char *why,
                                          void (*fn)(void))
{
	if (!fn)
		return -1;
	const int idx = g_count;
	record(name, fn);
	if (idx < g_count && g_tab[idx].fn == fn) {
		g_tab[idx].name = name;
		if (!g_tab[idx].no_rescue) {
			g_tab[idx].no_rescue = 1;
			g_no_rescue++;
		}
		g_tab[idx].no_rescue_why = why ? why : "caller-declared";
	}
	return forward_atexit(fn);
}

extern "C" void NSExitDumpBarrier(void)
{
	if (g_barrier >= 0) {
		fprintf(stderr, "[DUMP-REGISTRY] barrier already set at %d; second call ignored "
		        "(count now %d)\n", g_barrier, g_count);
		fflush(stderr);
		return;
	}
	g_barrier = g_count;
}

extern "C" void NSExitDumpRunPreBarrier(const char *why)
{
	/* barrier UNSET means we never reached ns_register_late_atexit_dumps() -- an exit
	 * before init_sdl(). Nothing is "pre-barrier" in that case because [DUMP-DONE] was
	 * never registered either; say so rather than rescuing the whole table. */
	if (g_barrier < 0) {
		fprintf(stderr, "[DUMP-REGISTRY] pre-barrier rescue SKIPPED: barrier=UNSET "
		        "(exit before ns_register_late_atexit_dumps) why=%s\n",
		        why ? why : "?");
		fflush(stderr);
		return;
	}

	int pending = 0, held = 0;
	for (int i = 0; i < g_barrier; i++) {
		if (g_tab[i].ran_by_us) continue;
		if (g_tab[i].no_rescue) held++; else pending++;
	}

	fprintf(stderr, "[DUMP-REGISTRY] pre-barrier rescue: why=%s pending=%d held=%d of %d "
	        "below barrier (pending = handlers _exit() would have discarded and we now "
	        "run; held = deliberately still skipped, each named below)\n",
	        why ? why : "?", pending, held, g_barrier);
	fflush(stderr);

	/* libc's order is LIFO, so rescue highest index first: a handler that expects the
	 * ones registered after it to have already run still sees that ordering. */
	char buf[256];
	for (int i = g_barrier - 1; i >= 0; i--) {
		if (g_tab[i].ran_by_us)
			continue;
		const char *n = g_tab[i].name ? g_tab[i].name
		                              : symbolise(g_tab[i].fn, buf, sizeof buf);
		if (g_tab[i].no_rescue) {
			/* Named, not silent: the whole point is that a skip is always on the
			 * record. This one is INTENDED -- see addr_is_ours(). */
			fprintf(stderr, "[DUMP-REGISTRY] held #%d %s reason=%s (NOT run: the bypass "
			        "must skip it)\n", i, n, g_tab[i].no_rescue_why
			                                   ? g_tab[i].no_rescue_why : "?");
			continue;
		}
		g_tab[i].ran_by_us = 1;
		/* Name it BEFORE running it: if a rescued handler crashes, the last line in the
		 * log names the culprit instead of leaving an unattributed abort. */
		fprintf(stderr, "[DUMP-REGISTRY] rescue #%d %s\n", i, n);
		fflush(stderr);
		g_tab[i].fn();
		g_rescued++;
	}
	fflush(NULL);
	fprintf(stderr, "[DUMP-REGISTRY] pre-barrier rescue done: ran=%d held=%d\n",
	        g_rescued, held);
	fflush(stderr);
}

extern "C" int NSExitDumpWasRun(void (*fn)(void))
{
	for (int i = 0; i < g_count; i++)
		if (g_tab[i].fn == fn && g_tab[i].ran_by_us)
			return 1;
	return 0;
}

namespace {
int fatal_function_is_held(void (*fn)(void), int count)
{
	/* A named alias must not bypass another registration's thread-affinity veto.
	 * The hold belongs to the callback's code, not its spelling or table slot. */
	for (int i = 0; i < count; i++)
		if (g_tab[i].fn == fn && g_tab[i].no_rescue)
			return 1;
	return 0;
}
}

extern "C" void NSExitDumpRunFatalRegistered(const char *why)
{
	/* Do not borrow term rescue: its same-image test admits generic atexit
	 * callbacks. Explicit diagnostic registration is the narrower opt-in here,
	 * not proof of arbitrary signal safety or of a stopped concurrent drain. */
	static unsigned char entered = 0;
	if (__atomic_test_and_set(&entered, __ATOMIC_SEQ_CST))
		return;
	/* Scoped to this drain, not the permanent once-latch: a later term drain
	 * must still identify itself as EXIT. Recursive calls leave this context set. */
	g_in_fatal_rescue = 1;
	const int count = g_count; /* bounded snapshot; new registrations are not chased */
	int ran = 0;
	for (int i = count - 1; i >= 0; i--) {
		Entry &entry = g_tab[i];
		if (!entry.explicit_dump || fatal_function_is_held(entry.fn, count) || NSExitDumpWasRun(entry.fn))
			continue;
		/* Claim all registrations of this callback before it runs. A recursive
		 * fatal or later pre-barrier rescue must not repeat a RAM image/summary. */
		for (int j = 0; j < count; j++)
			if (g_tab[j].fn == entry.fn)
				g_tab[j].ran_by_us = 1;
		fprintf(stderr, "[DUMP-REGISTRY] fatal rescue #%d %s why=%s\n",
		        i, entry.name, why ? why : "?");
		fflush(stderr);
		entry.fn();
		g_rescued++;
		ran++;
	}
	if (ran) {
		fprintf(stderr, "[DUMP-REGISTRY] fatal rescue done: ran=%d why=%s\n",
		        ran, why ? why : "?");
		fflush(stderr);
	}
	g_in_fatal_rescue = 0;
}

extern "C" int NSExitDumpInFatalRescue(void) { return g_in_fatal_rescue; }

extern "C" void NSExitDumpCensus(const char *tag)
{
	const int missing_expected = expected_missing_count();
	char missing_status[24];
	if (missing_expected < 0)
		snprintf(missing_status, sizeof missing_status, "UNMEASURED");
	else
		snprintf(missing_status, sizeof missing_status, "%d", missing_expected);
	if (missing_expected >= 0) {
		for (int i = 0; i < g_expected_count; i++)
			if (!expected_is_registered(g_expected[i]))
				fprintf(stderr, "[DUMP-REGISTRY] NOT-REGISTERED %s\n", g_expected[i].name);
	} else if (g_expected_count) {
		fprintf(stderr, "[DUMP-REGISTRY] EXPECTATIONS UNMEASURED: registry table "
		        "overflow prevents exact absence verdicts\n");
	}
	fprintf(stderr, "[DUMP-REGISTRY] census tag=%s intercepted=%d barrier=%s%d "
	        "pre_barrier=%d post_barrier=%d rescued=%d no_rescue=%d overflow=%d "
	        "expected=%d not_registered=%s expect_overflow=%d forward=%s\n",
	        tag ? tag : "?",
	        g_count,
	        g_barrier < 0 ? "UNSET:" : "", g_barrier < 0 ? 0 : g_barrier,
	        g_barrier < 0 ? 0 : g_barrier,
	        g_barrier < 0 ? g_count : (g_count - g_barrier),
	        g_rescued, g_no_rescue, g_overflow, g_expected_count,
	        missing_status,
	        g_expected_overflow,
	        g_real_atexit_missing ? "MISSING"
	                              : ((g_real_atexit || g_real_cxa_atexit) ? "ok" : "unused"));
	fflush(stderr);
}

extern "C" int NSExitDumpCount(void)          { return g_count; }
extern "C" int NSExitDumpPreBarrierCount(void){ return g_barrier < 0 ? 0 : g_barrier; }
extern "C" int NSExitDumpRanCount(void)       { return g_rescued; }
extern "C" int NSExitDumpOverflowCount(void)  { return g_overflow; }
extern "C" int NSExitDumpNoRescueCount(void)  { return g_no_rescue; }
extern "C" int NSExitDumpBarrierIsSet(void)   { return g_barrier >= 0 ? 1 : 0; }
extern "C" int NSExitDumpExpectedCount(void) { return g_expected_count; }
extern "C" int NSExitDumpMissingExpectedCount(void) { return expected_missing_count(); }
