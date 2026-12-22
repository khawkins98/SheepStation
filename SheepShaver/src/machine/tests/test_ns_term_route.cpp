/* #2958 ns_term_route.h: switch parse and the exit-status contract.
 *
 * The contract every consumer depends on: a SIGTERM'd emulator dies BY SIGTERM (wait status
 * WIFSIGNALED, WTERMSIG 15), so a shell sees 143 and Python's returncode is -15. Each case forks
 * a child that installs (or does not install) the route, keeps a second thread busy the way the
 * CPU thread is, and is then sent one process-directed SIGTERM by the parent.
 *
 * What this does NOT test: the Mach-fault race itself (the offline model in the #2958 evidence
 * folder does, at n=1000 per arm), or the real emulator (boots do). */
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "../../include/ns_term_route.h"

static int failures = 0;
#define CHECK(cond, what) do { if (!(cond)) { fprintf(stderr, "FAIL %s\n", what); ++failures; } } while (0)

static volatile unsigned long spin_counter;
static void *spin(void *)
{
	for (;;) ++spin_counter;
	return NULL;
}

/* Reports through the pipe whether a thread created AFTER install has SIGTERM blocked. */
static int report_fd = -1;
static void *report_mask(void *)
{
	sigset_t cur;
	pthread_sigmask(SIG_BLOCK, NULL, &cur);
	char c = sigismember(&cur, SIGTERM) ? 'B' : 'U';
	ssize_t r = write(report_fd, &c, 1);
	(void)r;
	return NULL;
}

static void handler_exit7(int) { _exit(7); }

enum Case { ROUTE, LEGACY, ROUTE_THEN_HANDLER };

struct Outcome {
	int status;
	char mask;          /* 'B' blocked in a later thread, 'U' unblocked */
	bool receipt;       /* "[TERM-ROUTE]" seen on the child's stderr */
	double term_to_exit_s;
};

static Outcome run_case(Case c)
{
	Outcome o = {0, '?', false, -1};
	int ready[2], err[2];
	if (pipe(ready) != 0 || pipe(err) != 0) { perror("pipe"); ++failures; return o; }
	pid_t pid = fork();
	if (pid == 0) {
		close(ready[0]); close(err[0]);
		dup2(err[1], 2);
		if (c != LEGACY && !ns_term_route_install()) _exit(90);
		if (c == ROUTE_THEN_HANDLER) signal(SIGTERM, handler_exit7);
		report_fd = ready[1];
		pthread_t t;
		pthread_create(&t, NULL, report_mask, NULL);
		pthread_join(t, NULL);
		pthread_create(&t, NULL, spin, NULL);   /* the busy "CPU" thread */
		for (;;) ++spin_counter;                  /* main thread busy too */
	}
	close(ready[1]); close(err[1]);
	char m = 0;
	CHECK(read(ready[0], &m, 1) == 1, "child ready byte");
	o.mask = m;
	struct timespec t0, t1;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	kill(pid, SIGTERM);
	int st = 0;
	while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
	clock_gettime(CLOCK_MONOTONIC, &t1);
	o.term_to_exit_s = (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9;
	o.status = st;
	char buf[512];
	ssize_t n;
	size_t used = 0;
	char all[2048] = {0};
	while ((n = read(err[0], buf, sizeof buf)) > 0) {
		size_t k = (size_t)n < sizeof all - 1 - used ? (size_t)n : sizeof all - 1 - used;
		memcpy(all + used, buf, k);
		used += k;
	}
	o.receipt = strstr(all, "[TERM-ROUTE] SIGTERM taken on the dedicated thread") != NULL;
	close(ready[0]); close(err[0]);
	return o;
}

/* Child-spawn cases (review of #2971): with the route installed, a child started by fork()+exec
 * (atfork handler), system() or popen() (NsTermRouteChildScope) must be stoppable by SIGTERM.
 * The child shell sends SIGTERM to itself: with SIGTERM unblocked it dies by signal 15; with it
 * blocked (inherited) the shell carries on and exits 3. Returns the child's wait status, or -1. */
static const char *kSelfTerm = "kill -TERM $$; exit 3";
enum Spawn { SPAWN_FORK, SPAWN_SYSTEM, SPAWN_POPEN, SPAWN_SYSTEM_NO_SCOPE };
static int spawned_status_in_routed_process(Spawn how)
{
	int res[2];
	if (pipe(res) != 0) return -1;
	pid_t pid = fork();
	if (pid == 0) {
		close(res[0]);
		int null_fd = open("/dev/null", O_WRONLY);
		if (null_fd >= 0) dup2(null_fd, 2);   /* keep the route receipt out of the test log */
		if (!ns_term_route_install()) _exit(90);
		int st = -1;
		if (how == SPAWN_FORK) {
			pid_t c = fork();
			if (c == 0) { execl("/bin/sh", "sh", "-c", kSelfTerm, (char *)NULL); _exit(127); }
			while (waitpid(c, &st, 0) < 0 && errno == EINTR) {}
		} else if (how == SPAWN_SYSTEM) {
			NsTermRouteChildScope scope;
			st = system(kSelfTerm);
		} else if (how == SPAWN_SYSTEM_NO_SCOPE) {
			st = system(kSelfTerm);
		} else {
			FILE *f;
			{
				NsTermRouteChildScope scope;
				f = popen(kSelfTerm, "r");
			}
			st = f ? pclose(f) : -1;
		}
		/* The routed process's own mask must be intact after the scope. */
		sigset_t cur;
		pthread_sigmask(SIG_BLOCK, NULL, &cur);
		int out[2] = { st, sigismember(&cur, SIGTERM) };
		ssize_t w = write(res[1], out, sizeof out);
		(void)w;
		_exit(0);
	}
	close(res[1]);
	int out[2] = { -1, -1 };
	ssize_t r = read(res[0], out, sizeof out);
	int st = 0;
	while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
	close(res[0]);
	if (r != (ssize_t)sizeof out) return -1;
	CHECK(out[1] == 1, "routed process keeps SIGTERM blocked after the spawn");
	return out[0];
}

/* Broken-stderr case: stderr is a pipe whose reader has gone. The receipt write() must not turn
 * the TERM into a SIGPIPE death (signal 13). */
static int broken_stderr_status(void)
{
	int ready[2], err[2];
	if (pipe(ready) != 0 || pipe(err) != 0) return -1;
	pid_t pid = fork();
	if (pid == 0) {
		close(ready[0]); close(err[0]);
		dup2(err[1], 2); close(err[1]);
		signal(SIGPIPE, SIG_DFL);
		if (!ns_term_route_install()) _exit(90);
		char c = 'R';
		ssize_t w = write(ready[1], &c, 1);
		(void)w;
		for (;;) pause();
	}
	close(ready[1]); close(err[1]);
	close(err[0]);                    /* the reader goes away before the TERM */
	char c;
	CHECK(read(ready[0], &c, 1) == 1, "broken-stderr child ready");
	kill(pid, SIGTERM);
	int st = 0;
	while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
	close(ready[0]);
	return st;
}

int main()
{
	/* Switch parse: unset/empty/"1" = route, "0" = legacy, anything else refused. */
	CHECK(ns_term_route_parse(NULL) == NS_TERM_ROUTE_ON, "parse unset");
	CHECK(ns_term_route_parse("") == NS_TERM_ROUTE_ON, "parse empty");
	CHECK(ns_term_route_parse("1") == NS_TERM_ROUTE_ON, "parse 1");
	CHECK(ns_term_route_parse("0") == NS_TERM_ROUTE_LEGACY, "parse 0");
	CHECK(ns_term_route_parse("yes") == NS_TERM_ROUTE_INVALID, "parse yes refused");
	CHECK(ns_term_route_parse("00") == NS_TERM_ROUTE_INVALID, "parse 00 refused");
	CHECK(ns_term_route_parse("1 ") == NS_TERM_ROUTE_INVALID, "parse trailing space refused");

	/* Route: dies by SIGTERM, not by exit; later threads inherit the block; one receipt. */
	Outcome r = run_case(ROUTE);
	CHECK(WIFSIGNALED(r.status) && WTERMSIG(r.status) == SIGTERM, "route: killed by SIGTERM");
	CHECK(!WIFEXITED(r.status), "route: not a normal exit (Python would read 143, not -15)");
	CHECK(r.mask == 'B', "route: thread created after install has SIGTERM blocked");
	CHECK(r.receipt, "route: [TERM-ROUTE] receipt on stderr");
	CHECK(r.term_to_exit_s < 5.0, "route: TERM-to-exit bounded");

	/* Legacy control: the historical default action gives the same wait status. */
	Outcome l = run_case(LEGACY);
	CHECK(WIFSIGNALED(l.status) && WTERMSIG(l.status) == SIGTERM, "legacy: killed by SIGTERM");
	CHECK(l.mask == 'U', "legacy: SIGTERM not blocked");
	CHECK(!l.receipt, "legacy: no route receipt");
	CHECK(r.status == l.status, "route and legacy wait statuses identical");

	/* A handler installed after the route must not turn TERM into "keep running" or exit 7. */
	Outcome h = run_case(ROUTE_THEN_HANDLER);
	CHECK(WIFSIGNALED(h.status) && WTERMSIG(h.status) == SIGTERM, "route+handler: still killed by SIGTERM");

	/* Children of a routed process can still be stopped by SIGTERM. */
	int fs = spawned_status_in_routed_process(SPAWN_FORK);
	CHECK(fs != -1 && WIFSIGNALED(fs) && WTERMSIG(fs) == SIGTERM, "fork child: SIGTERM unblocked (atfork)");
	int ss = spawned_status_in_routed_process(SPAWN_SYSTEM);
	CHECK(ss != -1 && WIFSIGNALED(ss) && WTERMSIG(ss) == SIGTERM, "system() child: SIGTERM unblocked (scope)");
	int ps = spawned_status_in_routed_process(SPAWN_POPEN);
	CHECK(ps != -1 && WIFSIGNALED(ps) && WTERMSIG(ps) == SIGTERM, "popen() child: SIGTERM unblocked (scope)");
	/* Control: without the scope a posix_spawn child inherits the block (exit 3), which is why
	 * the scope exists; if this ever flips, libc changed and the scope may be redundant. */
	int ns = spawned_status_in_routed_process(SPAWN_SYSTEM_NO_SCOPE);
	CHECK(ns != -1 && WIFEXITED(ns) && WEXITSTATUS(ns) == 3, "control: unscoped system() child inherits the block");

	/* The SIGPIPE outcome without the fix is intermittent (measured: some trials end by
	 * SIGTERM anyway), so repeat; every trial must end by SIGTERM. */
	int bs = 0, bad = 0;
	for (int i = 0; i < 300; ++i) {
		bs = broken_stderr_status();
		if (!(WIFSIGNALED(bs) && WTERMSIG(bs) == SIGTERM)) { ++bad; break; }
	}
	CHECK(bad == 0, "broken stderr: still killed by SIGTERM, not SIGPIPE (300 trials)");

	printf("fork=0x%x system=0x%x popen=0x%x system-unscoped=0x%x broken-stderr=0x%x\n", fs, ss, ps, ns, bs);
	printf("route status=0x%x (%.3fs)  legacy status=0x%x (%.3fs)  route+handler status=0x%x\n",
	       r.status, r.term_to_exit_s, l.status, l.term_to_exit_s, h.status);
	if (failures) {
		fprintf(stderr, "test_ns_term_route: %d failure(s)\n", failures);
		return 1;
	}
	printf("test_ns_term_route: PASS\n");
	return 0;
}
