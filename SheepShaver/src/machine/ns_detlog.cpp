/*
 *  ns_detlog.cpp -- run-to-run determinism event log (NS_DETLOG, #1938 Stage A)
 *
 *  Contract, sites and limits: ../include/ns_detlog.h.  This file owns the rings, the
 *  env parse, and the async-signal-safe writer.  It has no emulator dependency so
 *  machine/test_ns_detlog.cpp can exercise it standalone.
 */
#include "ns_detlog.h"
#include "ns_guest_cap.h"
#include "ns_virt_tick.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

#ifndef NS_DETLOG_STANDALONE_TEST
#include "ns_exit_dumps.h"
#endif

static_assert(sizeof(struct ns_detlog_rec) == NS_DETLOG_REC_BYTES, "record layout");
static_assert(sizeof(struct ns_detlog_header) == NS_DETLOG_HEADER_BYTES, "header layout");
/* The byte offsets ss-determinism-diff's HEADER_FMT/REC_FMT assume (packed little-endian).
 * test_ss_determinism_diff.py asserts the Python side of the same numbers. */
static_assert(offsetof(struct ns_detlog_rec, ord) == 16, "rec.ord offset");
static_assert(offsetof(struct ns_detlog_rec, value) == 48, "rec.value offset");
static_assert(offsetof(struct ns_detlog_header, budget) == 32, "header.budget offset");
static_assert(offsetof(struct ns_detlog_header, final_ord) == 112, "header.final_ord offset");
static_assert(offsetof(struct ns_detlog_header, build) == 168, "header.build offset");
static_assert(offsetof(struct ns_detlog_header, budget_work) == 200, "header.budget_work offset");
static_assert(offsetof(struct ns_detlog_header, final_work) == 208, "header.final_work offset");

int ns_detlog_on = 0;

namespace {

struct Ring {
	ns_detlog_rec *buf;
	uint64_t cap;
	uint64_t stored;     /* CPU ring: plain count published with release; host ring: unused */
	uint64_t seen;       /* records attempted (seq source) */
	uint64_t dropped;
};

/* CPU ring: single producer (the CPU thread).  `stored` is published with a release store
 * after the record body is written, so the flusher's acquire load never exposes a torn
 * record.  Host ring: many producers; a slot is reserved with fetch_add on `seen` and made
 * visible by a release store of its `kind` byte (0 = never committed). */
Ring s_cpu = {};
Ring s_host = {};

char s_path[1024];
uint64_t s_budget = 0;          /* 0 = no budget */
uint64_t s_budget_work = 0;     /* #2003: 0 = no work budget */
uint32_t s_end_budget = NS_DETLOG_END_BUDGET;  /* which budget froze the log */
uint64_t s_final_work = 0;
int s_stopped = 0;              /* CPU thread only after arming; read by flusher */
uint64_t s_after_stop = 0;
uint64_t s_final_ord[NS_DETLOG_NORD];
uint64_t s_prev_ord[NS_DETLOG_NORD];
int s_have_prev = 0;
int s_flushed = 0;              /* atomic flag: first flush wins */
uint64_t s_exe_fnv = 0, s_exe_size = 0, s_init_unix_s = 0;
int s_armed_once = 0;
void (*s_stop_hook)(void) = 0;

ns_detlog_rec *map_ring(uint64_t cap)
{
	const size_t bytes = (size_t)cap * sizeof(ns_detlog_rec);
	void *p = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
	return p == MAP_FAILED ? NULL : (ns_detlog_rec *)p;
}

uint64_t parse_u64(const char *s, int *ok)
{
	*ok = 0;
	if (!s || !*s || s[0] < '0' || s[0] > '9')
		return 0;
	char *end = NULL;
	errno = 0;
	unsigned long long v = strtoull(s, &end, 0);
	if (errno || !end || *end)
		return 0;
	*ok = 1;
	return (uint64_t)v;
}

/* FNV-1a 64 of the running executable.  Init-time only: binds both arms of a diff to one
 * binary by content rather than by path or mtime. */
void hash_executable(void)
{
	char exe[1024];
	exe[0] = 0;
#if defined(__APPLE__)
	uint32_t n = sizeof exe;
	if (_NSGetExecutablePath(exe, &n) != 0)
		exe[0] = 0;
#else
	ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
	exe[n > 0 ? n : 0] = 0;
#endif
	if (!exe[0])
		return;
	int fd = open(exe, O_RDONLY);
	if (fd < 0)
		return;
	uint64_t h = 1469598103934665603ull, total = 0;
	static unsigned char chunk[1 << 16];
	for (;;) {
		ssize_t r = read(fd, chunk, sizeof chunk);
		if (r <= 0)
			break;
		for (ssize_t i = 0; i < r; i++) {
			h ^= chunk[i];
			h *= 1099511628211ull;
		}
		total += (uint64_t)r;
	}
	close(fd);
	s_exe_fnv = h;
	s_exe_size = total;
}

bool write_all(int fd, const void *p, size_t n)
{
	const char *c = (const char *)p;
	while (n) {
		ssize_t w = write(fd, c, n);
		if (w < 0) {
			if (errno == EINTR)
				continue;
			return false;
		}
		c += w;
		n -= (size_t)w;
	}
	return true;
}

#ifndef NS_DETLOG_STANDALONE_TEST
void exit_flush(void)
{
	/* Controlled CPU fatal rescue runs before abort(), so this registered writer
	 * wins the flush latch before SIGABRT can. Preserve that fatal reason without
	 * dropping term/libc rescue coverage; an already frozen budget still wins. */
	ns_detlog_flush(NSExitDumpInFatalRescue() ? NS_DETLOG_END_ABORT : NS_DETLOG_END_EXIT);
}
#endif

struct sigaction s_prev_abrt;

void abort_flush(int sig)
{
	ns_detlog_flush(NS_DETLOG_END_ABORT);
	/* Re-raise with the previous disposition so the process still dies of SIGABRT and the
	 * crash report / exit status are exactly what they would have been without the log. */
	sigaction(sig, &s_prev_abrt, NULL);
	raise(sig);
}

int arm(const char *path, uint64_t cpu_cap, uint64_t host_cap, uint64_t budget)
{
	if (s_armed_once)
		return ns_detlog_on;
	s_armed_once = 1;
	if (!path || !*path || cpu_cap == 0 || host_cap == 0)
		return 0;
	if (strlen(path) >= sizeof s_path)
		return 0;
	strcpy(s_path, path);
	s_cpu.buf = map_ring(cpu_cap);
	s_host.buf = map_ring(host_cap);
	if (!s_cpu.buf || !s_host.buf)
		return 0;
	s_cpu.cap = cpu_cap;
	s_host.cap = host_cap;
	s_budget = budget;
	s_init_unix_s = (uint64_t)time(NULL);
	__atomic_store_n(&ns_detlog_on, 1, __ATOMIC_RELEASE);
	return 1;
}

} // namespace

extern "C" {

void ns_detlog_set_stop_hook(void (*fn)(void)) { s_stop_hook = fn; }

int ns_detlog_init_explicit(const char *path, uint64_t cpu_capacity, uint64_t host_capacity,
                            uint64_t budget)
{
	return arm(path, cpu_capacity, host_capacity, budget);
}

int ns_detlog_init_from_env(void)
{
	if (s_armed_once)
		return ns_detlog_on;
	const char *p = getenv("NS_DETLOG");
	if (!p || !*p || strcmp(p, "0") == 0) {
		s_armed_once = 1;
		return 0;
	}
	/* A relative path resolves against $HOME: the slot wrapper sets HOME=<rundir>, so
	 * NS_DETLOG=detlog.bin lands in the run directory the diff tool is handed. */
	char full[1024];
	if (p[0] == '/') {
		snprintf(full, sizeof full, "%s", p);
	} else {
		const char *home = getenv("HOME");
		snprintf(full, sizeof full, "%s/%s", (home && *home) ? home : ".", p);
	}
	int ok = 0;
	uint64_t cap = 1ull << 20;          /* 64 MiB of address space, touched only as used */
	const char *c = getenv("NS_DETLOG_CAP");
	if (c && *c) {
		uint64_t v = parse_u64(c, &ok);
		if (!ok || v == 0 || v > (1ull << 26)) {
			fprintf(stderr, "[DETLOG] FATAL NS_DETLOG_CAP='%s' must be 1..67108864 records\n", c);
			fflush(stderr);
			exit(2);
		}
		cap = v;
	}
	uint64_t budget = 0, budget_work = 0;
	const char *b = getenv("NS_DETLOG_BUDGET");
	const char *bw = getenv("NS_DETLOG_BUDGET_WORK");
	const char *why = NULL;
	if (ns_detlog_parse_budgets(b, bw, &budget, &budget_work, &why) != 0) {
		fprintf(stderr, "[DETLOG] FATAL NS_DETLOG_BUDGET='%s' NS_DETLOG_BUDGET_WORK='%s': %s\n",
		        b ? b : "", bw ? bw : "", why);
		fflush(stderr);
		exit(2);
	}
	/* A malformed request is FATAL for the same reason as NS_RTC_EPOCH: a determinism arm
	 * that silently ran unlogged would look like a measured run and not be one. */
	if (!arm(full, cap, NS_DETLOG_HOST_CAP, budget)) {
		fprintf(stderr, "[DETLOG] FATAL could not arm NS_DETLOG='%s' (path too long or mmap failed)\n", full);
		fflush(stderr);
		exit(2);
	}
	s_budget_work = budget_work;
	hash_executable();
#ifndef NS_DETLOG_STANDALONE_TEST
	NS_EXIT_DUMP(exit_flush);
#endif
	struct sigaction sa;
	memset(&sa, 0, sizeof sa);
	sa.sa_handler = abort_flush;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGABRT, &sa, &s_prev_abrt);
	fprintf(stderr, "[DETLOG] ARMED path=%s cpu_capacity=%llu host_capacity=%llu budget=%llu(0=none) "
	        "budget_work=%llu(0=none; #1950 work units, needs NS_VIRT_TICK=icount or NS_GUEST_CLOCK=work) "
	        "exe_fnv64=%016llx exe_size=%llu (records CPU-thread TB/DEC/VIA-timer/Microseconds "
	        "reads, HLE Time Manager calls, consuming interrupt polls, POW-nap exits; host "
	        "0x16a/0x20c/SetInterruptFlag writes and scheduler fires; "
	        "written once at exit)\n",
	        full, (unsigned long long)cap, (unsigned long long)NS_DETLOG_HOST_CAP,
	        (unsigned long long)budget, (unsigned long long)budget_work,
	        (unsigned long long)s_exe_fnv, (unsigned long long)s_exe_size);
	return 1;
}

int ns_detlog_cpu(uint8_t kind, uint32_t pc, uint64_t value, uint32_t aux, uint32_t reghash,
                  const uint64_t ord[NS_DETLOG_NORD])
{
	if (!ns_detlog_on)
		return 0;
	if (s_stopped) {
		s_after_stop++;
		return 0;
	}
	/* Lane label: the counter that advanced most since the previous CPU record. */
	uint8_t lane = NS_DETLOG_LANE_NONE;
	if (s_have_prev) {
		uint64_t best = 0;
		for (unsigned i = 0; i < NS_DETLOG_NORD; i++) {
			const uint64_t d = ord[i] - s_prev_ord[i];
			if (d > best) { best = d; lane = (uint8_t)i; }
		}
	}
	memcpy(s_prev_ord, ord, sizeof s_prev_ord);
	s_have_prev = 1;

	const uint64_t seq = s_cpu.seen++;
	const uint64_t n = s_cpu.stored;
	if (n < s_cpu.cap) {
		ns_detlog_rec *r = &s_cpu.buf[n];
		r->kind = kind;
		r->lane = lane;
		r->reserved = 0;
		r->pc = pc;
		r->seq = seq;
		memcpy(r->ord, ord, sizeof r->ord);
		r->value = value;
		r->reghash = reghash;
		r->aux = aux;
		__atomic_store_n(&s_cpu.stored, n + 1, __ATOMIC_RELEASE);
	} else {
		s_cpu.dropped++;
	}
	/* #2003: the work counter is read on the CPU thread, its only writer, so this is the exact
	 * value at this record.  Unarmed NS_VIRT_TICK leaves it 0 (the budget is refused at init in
	 * that case, see ns_detlog_require_work_counter). */
	const uint64_t work = ns_virt_tick_state()->work;
	const bool rec_hit = s_budget && s_cpu.seen >= s_budget;
	const bool work_hit = s_budget_work && ns_guest_cap_reached(work, s_budget_work);
	if (rec_hit || work_hit) {
		/* Freeze here, at a record both arms reach at the same point if they have not
		 * diverged, then write the file immediately (one-off I/O at the end of the run) so
		 * the log survives even if the teardown that follows fails.  When both budgets land
		 * on one record the RECORD budget is named: it is the pre-#2003 contract, and the
		 * header still carries both armed values for the diff tool to compare. */
		s_stopped = 1;
		s_end_budget = rec_hit ? NS_DETLOG_END_BUDGET : NS_DETLOG_END_BUDGET_WORK;
		s_final_work = work;
		memcpy(s_final_ord, ord, sizeof s_final_ord);
		fprintf(stderr, "[DETLOG] BUDGET reached kind=%s at cpu_record=%llu work=%llu "
		        "(budget=%llu budget_work=%llu) ord legacy-jit=%llu "
		        "cached-interp=%llu ijit=%llu interp-insn=%llu; requesting clean stop\n",
		        rec_hit ? "records" : "work",
		        (unsigned long long)s_cpu.seen, (unsigned long long)work,
		        (unsigned long long)s_budget, (unsigned long long)s_budget_work,
		        (unsigned long long)ord[0],
		        (unsigned long long)ord[1], (unsigned long long)ord[2],
		        (unsigned long long)ord[3]);
		ns_detlog_flush(s_end_budget);
		if (s_stop_hook)
			s_stop_hook();
		return 1;
	}
	return 0;
}

void ns_detlog_host(uint8_t kind, uint64_t value, uint32_t aux,
                    const uint64_t approx_ord[NS_DETLOG_NORD])
{
	if (!ns_detlog_on || __atomic_load_n(&s_stopped, __ATOMIC_RELAXED) ||
	    __atomic_load_n(&s_flushed, __ATOMIC_RELAXED))
		return;
	const uint64_t seq = __atomic_fetch_add(&s_host.seen, 1, __ATOMIC_RELAXED);
	if (seq >= s_host.cap) {
		__atomic_fetch_add(&s_host.dropped, 1, __ATOMIC_RELAXED);
		return;
	}
	ns_detlog_rec *r = &s_host.buf[seq];
	r->lane = NS_DETLOG_LANE_NONE;
	r->reserved = 0;
	r->pc = 0;
	r->seq = seq;
	memcpy(r->ord, approx_ord, sizeof r->ord);
	r->value = value;
	r->reghash = 0;
	r->aux = aux;
	__atomic_store_n(&r->kind, kind, __ATOMIC_RELEASE);
}

void ns_detlog_flush(uint32_t end_reason)
{
	if (!ns_detlog_on)
		return;
	int expected = 0;
	if (!__atomic_compare_exchange_n(&s_flushed, &expected, 1, false, __ATOMIC_ACQ_REL,
	                                 __ATOMIC_ACQUIRE))
		return;
	ns_detlog_header h;
	memset(&h, 0, sizeof h);
	memcpy(h.magic, NS_DETLOG_MAGIC, 8);
	h.version = NS_DETLOG_VERSION;
	h.header_bytes = NS_DETLOG_HEADER_BYTES;
	h.rec_bytes = NS_DETLOG_REC_BYTES;
	h.end_reason = end_reason;
	h.pid = (uint32_t)getpid();
	h.flags = (s_budget ? NS_DETLOG_FLAG_BUDGET_RECORDS : 0u) |
	          (s_budget_work ? NS_DETLOG_FLAG_BUDGET_WORK : 0u);
	h.budget = s_budget;
	h.budget_work = s_budget_work;
	/* Not stopped: the counter as it stands at the flush.  From the SIGABRT or an exit path
	 * that may be another thread, so it is then an approximate read (reporting only). */
	h.final_work = s_stopped ? s_final_work : ns_virt_tick_state()->work;
	h.cpu_capacity = s_cpu.cap;
	h.cpu_stored = __atomic_load_n(&s_cpu.stored, __ATOMIC_ACQUIRE);
	h.cpu_seen = s_cpu.seen;
	h.cpu_dropped = s_cpu.dropped;
	h.cpu_after_stop = s_after_stop;
	h.host_capacity = s_host.cap;
	uint64_t hseen = __atomic_load_n(&s_host.seen, __ATOMIC_ACQUIRE);
	h.host_seen = hseen;
	h.host_stored = hseen < s_host.cap ? hseen : s_host.cap;
	h.host_dropped = __atomic_load_n(&s_host.dropped, __ATOMIC_RELAXED);
	if (s_stopped)
		memcpy(h.final_ord, s_final_ord, sizeof h.final_ord);
	else if (h.cpu_stored)
		memcpy(h.final_ord, s_cpu.buf[h.cpu_stored - 1].ord, sizeof h.final_ord);
	h.exe_fnv64 = s_exe_fnv;
	h.exe_size = s_exe_size;
	h.init_unix_s = s_init_unix_s;
	/* Not __DATE__/__TIME__ (#1957): a compile timestamp made every rebuild of one commit a
	 * different binary, so a lost binary could never be re-established by rebuilding.  The
	 * executable is identified by exe_fnv64/exe_size above; this field is a fixed marker so a
	 * reader can tell a post-#1957 header from an older one that carried a date. */
	strncpy(h.build, "no-build-date (#1957)", sizeof h.build - 1);

	/* Only open/write/close from here on: this runs from the SIGABRT handler too. */
	int fd = open(s_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0)
		return;
	bool ok = write_all(fd, &h, sizeof h);
	if (ok && h.cpu_stored)
		ok = write_all(fd, s_cpu.buf, (size_t)h.cpu_stored * sizeof(ns_detlog_rec));
	if (ok && h.host_stored)
		ok = write_all(fd, s_host.buf, (size_t)h.host_stored * sizeof(ns_detlog_rec));
	close(fd);
	if (end_reason != NS_DETLOG_END_ABORT) {
		fprintf(stderr, "[DETLOG] WROTE %s end=%s cpu_stored=%llu cpu_seen=%llu "
		        "cpu_dropped=%llu cpu_after_stop=%llu host_stored=%llu host_dropped=%llu%s\n",
		        s_path,
		        end_reason == NS_DETLOG_END_BUDGET ? "BUDGET" :
		        end_reason == NS_DETLOG_END_BUDGET_WORK ? "BUDGET-WORK" : "EXIT",
		        (unsigned long long)h.cpu_stored, (unsigned long long)h.cpu_seen,
		        (unsigned long long)h.cpu_dropped, (unsigned long long)h.cpu_after_stop,
		        (unsigned long long)h.host_stored, (unsigned long long)h.host_dropped,
		        ok ? "" : " WRITE-FAILED");
		fflush(stderr);
	}
}

uint64_t ns_detlog_cpu_stored(void) { return __atomic_load_n(&s_cpu.stored, __ATOMIC_ACQUIRE); }
uint64_t ns_detlog_cpu_dropped(void) { return s_cpu.dropped; }
uint64_t ns_detlog_host_stored(void)
{
	uint64_t s = __atomic_load_n(&s_host.seen, __ATOMIC_ACQUIRE);
	return s < s_host.cap ? s : s_host.cap;
}
int ns_detlog_stopped(void) { return s_stopped; }

void ns_detlog_set_budget_work_for_test(uint64_t budget_work) { s_budget_work = budget_work; }

uint64_t ns_detlog_budget_work(void) { return s_budget_work; }

int ns_detlog_parse_budgets(const char *budget_env, const char *budget_work_env,
                            uint64_t *records, uint64_t *work, const char **why)
{
	*records = 0;
	*work = 0;
	int kind = NS_GUEST_CAP_NONE;
	uint64_t v = 0;
	const int r = ns_guest_cap_parse(budget_env,
	                                 NS_GUEST_CAP_ALLOW(NS_GUEST_CAP_RECORDS) |
	                                 NS_GUEST_CAP_ALLOW(NS_GUEST_CAP_WORK),
	                                 NS_GUEST_CAP_RECORDS, &kind, &v);
	if (r < 0) {
		*why = "NS_DETLOG_BUDGET must be a positive record count, records:<n> or work:<n>";
		return -1;
	}
	if (r > 0) {
		if (kind == NS_GUEST_CAP_WORK)
			*work = v;
		else
			*records = v;
	}
	if (budget_work_env && *budget_work_env) {
		int wk = NS_GUEST_CAP_NONE;
		uint64_t wv = 0;
		if (ns_guest_cap_parse(budget_work_env, NS_GUEST_CAP_ALLOW(NS_GUEST_CAP_WORK),
		                       NS_GUEST_CAP_WORK, &wk, &wv) <= 0) {
			*why = "NS_DETLOG_BUDGET_WORK must be a positive number of work units";
			return -1;
		}
		if (*work) {
			/* Two spellings of one budget: refuse rather than silently prefer one. */
			*why = "a work budget is given twice (NS_DETLOG_BUDGET=work:<n> and "
			       "NS_DETLOG_BUDGET_WORK); set one";
			return -1;
		}
		*work = wv;
	}
	return 0;
}

void ns_detlog_require_work_counter(int counting)
{
	if (!s_budget_work || counting)
		return;
	fprintf(stderr, "[DETLOG] FATAL NS_DETLOG_BUDGET_WORK=%llu needs the #1950 work counter, "
	        "which counts only under NS_VIRT_TICK=icount (#1978) or NS_GUEST_CLOCK=work (#1994); it is "
	        "not counting, so the "
	        "budget could never be reached -- refusing to run an unbounded arm that looks "
	        "budgeted\n", (unsigned long long)s_budget_work);
	fflush(stderr);
	exit(2);
}

void ns_detlog_reset_for_test(void)
{
	if (s_cpu.buf) munmap(s_cpu.buf, (size_t)s_cpu.cap * sizeof(ns_detlog_rec));
	if (s_host.buf) munmap(s_host.buf, (size_t)s_host.cap * sizeof(ns_detlog_rec));
	s_cpu = Ring();
	s_host = Ring();
	s_budget = 0;
	s_budget_work = 0;
	s_end_budget = NS_DETLOG_END_BUDGET;
	s_final_work = 0;
	s_stopped = 0;
	s_after_stop = 0;
	s_have_prev = 0;
	s_flushed = 0;
	s_armed_once = 0;
	s_stop_hook = 0;
	ns_detlog_on = 0;
}

} // extern "C"
