/*
 *  test_ns_exit_dumps.cpp -- the exit-dump interposer, tested on the failure it exists for.
 *
 *  The defect: [DUMP-DONE]'s _exit() silently discarded every atexit handler registered
 *  before it, so an instrument's absent output was indistinguishable from a measured zero.
 *  The regression this suite must catch is therefore not "does the registry compile" but
 *  "would a registration that USED to be silently dropped now either run or be named".
 *
 *  ZERO RULE (ns_instrument_guard.h): every assertion below that counts something also
 *  asserts the count is non-vacuous -- a suite that passed because nothing was registered
 *  would be exactly the failure mode under test.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include <unistd.h>
#include <sys/wait.h>

#include "ns_exit_dumps.h"

static int g_child_pipe_fd = -1;
static void child_write_char(char ch)
{
	if (g_child_pipe_fd >= 0) {
		const ssize_t n = write(g_child_pipe_fd, &ch, 1);
		assert(n == 1);
	}
}
static void child_first(void)  { child_write_char('1'); }
static void child_second(void) { child_write_char('2'); }
static void child_held(void)   { child_write_char('H'); }

static int ran_pre_a = 0, ran_pre_b = 0, ran_post = 0, ran_foreign = 0;

static void pre_a(void)    { ran_pre_a++; }
static void pre_b(void)    { ran_pre_b++; }
static void post_one(void) { ran_post++; }
/* Stands in for SDL_Quit: a handler the bypass must NOT run. In the emulator that
 * property is detected from the handler's mach-o image; here we declare it. */
static void unsafe_off_main(void) { ran_foreign++; }
static void expected_later(void) { }
static void intentionally_missing(void) { }
static void same_name_a(void) { }
static void same_name_b(void) { }
static void overflow_filler(void) { }
static void overflow_target(void) { }

int main(void)
{
	/* 0. Real normal-exit libc forwarding (atexit on macOS, __cxa_atexit fallback on
	 *    Linux glibc) runs in a clean child BEFORE any parent registration. */
	{
		int order_pipe[2], err_pipe[2];
		assert(pipe(order_pipe) == 0);
		assert(pipe(err_pipe) == 0);
		fflush(NULL);
		const pid_t pid = fork();
		assert(pid >= 0);
		if (pid == 0) {
			close(order_pipe[0]);
			close(err_pipe[0]);
			assert(dup2(err_pipe[1], STDERR_FILENO) >= 0);
			close(err_pipe[1]);
			g_child_pipe_fd = order_pipe[1];
			assert(atexit(child_first) == 0);
			assert(NS_EXIT_DUMP(child_second) == 0);
			assert(NSExitDumpRegisterNoRescue("child_held", "normal-exit-test",
			                                  child_held) == 0);
			NSExitDumpCensus("child-normal-exit");
			exit(0);
		}
		close(order_pipe[1]);
		close(err_pipe[1]);
		char order[16] = {};
		size_t order_len = 0;
		while (order_len + 1 < sizeof(order)) {
			const ssize_t n = read(order_pipe[0], order + order_len,
			                       sizeof(order) - 1 - order_len);
			if (n <= 0) break;
			order_len += (size_t)n;
		}
		close(order_pipe[0]);
		char errbuf[1024] = {};
		size_t err_len = 0;
		while (err_len + 1 < sizeof(errbuf)) {
			const ssize_t n = read(err_pipe[0], errbuf + err_len,
			                       sizeof(errbuf) - 1 - err_len);
			if (n <= 0) break;
			err_len += (size_t)n;
		}
		close(err_pipe[0]);
		int st = 0;
		assert(waitpid(pid, &st, 0) == pid);
		assert(WIFEXITED(st) && WEXITSTATUS(st) == 0);
		assert(strcmp(order, "H21") == 0);
		assert(strstr(errbuf, "forward=ok") != NULL);
		assert(strstr(errbuf, "FATAL-INSTRUMENT") == NULL);
	}

	/* 1. A fresh process has intercepted nothing. This is the "nothing was registered"
	 *    rendering -- distinct from "the registry never ran", which is the ABSENCE of a
	 *    census line and cannot be expressed as a number. */
	assert(NSExitDumpCount() == 0);
	assert(NSExitDumpBarrierIsSet() == 0);
	assert(NSExitDumpExpectedCount() == 0);

	/* An owner-declared exact identity is missing until the named registration
	 * arrives. The intentionally absent second one exercises the negative receipt. */
	assert(NSExitDumpExpectNamed("expected_later", expected_later) == 0);
	assert(NSExitDumpExpectNamed("expected_later", expected_later) == 0);
	assert(NSExitDumpExpectedCount() == 1);
	assert(NSExitDumpMissingExpectedCount() == 1);
	NS_EXIT_DUMP(expected_later);
	assert(NSExitDumpMissingExpectedCount() == 0);
	assert(NSExitDumpExpectNamed("intentionally_missing", intentionally_missing) == 0);
	/* A matching spelling is not enough: the callback is part of the identity. */
	assert(NSExitDumpExpectNamed("same_name", same_name_a) == 0);
	assert(NSExitDumpRegisterNamed("same_name", same_name_b) == 0);
	assert(NSExitDumpExpectedCount() == 3);
	assert(NSExitDumpMissingExpectedCount() == 2);

	/* 2. Pre-barrier registrations -- the set _exit() used to discard.
	 *    One through a bare atexit() (the interposer must catch it with no cooperation
	 *    from the caller: that is the whole point) and one through the named macro. */
	atexit(pre_a);
	NS_EXIT_DUMP(pre_b);
	NSExitDumpRegisterNoRescue("unsafe_off_main", "test: stands in for SDL_Quit",
	                           unsafe_off_main);
	assert(NSExitDumpCount() == 5);
	assert(NSExitDumpNoRescueCount() == 1);

	/* 3. The barrier. Everything above is now pre-barrier. */
	NSExitDumpBarrier();
	assert(NSExitDumpBarrierIsSet() == 1);
	assert(NSExitDumpPreBarrierCount() == 5);

	/* 4. A post-barrier registration -- libc reaches these on its own; the rescue must
	 *    NOT touch them, or they would run twice on the normal exit path. */
	atexit(post_one);
	assert(NSExitDumpCount() == 6);

	/* 5. The rescue. */
	NSExitDumpRunPreBarrier("unit-test");

	/* Non-vacuity first: if this were 0 every assertion below would pass trivially. */
	assert(NSExitDumpPreBarrierCount() > 0);

	assert(ran_pre_a == 1);              /* bare atexit(), pre-barrier -> RESCUED       */
	assert(ran_pre_b == 1);              /* NS_EXIT_DUMP, pre-barrier  -> RESCUED       */
	assert(ran_foreign == 0);            /* declared unsafe            -> HELD, named   */
	assert(ran_post == 0);               /* post-barrier               -> libc's job    */
	assert(NSExitDumpRanCount() == 4);

	/* 6. Idempotent: a second rescue must not double-run anything. A handler that
	 *    printed a summary twice would corrupt exactly the receipts this exists to
	 *    protect. */
	NSExitDumpRunPreBarrier("unit-test-second-call");
	assert(ran_pre_a == 1 && ran_pre_b == 1);
	assert(NSExitDumpRanCount() == 4);

	/* 7. Nothing was lost to the table cap. A non-zero here means the census itself is
	 *    incomplete, which would put us back in "a skip you cannot see". */
	assert(NSExitDumpOverflowCount() == 0);
	/* Before an overflow, both deliberately missing identities render separately:
	 * one was never registered and one had only a same-name wrong callback. */
	NSExitDumpCensus("unit-test-before-overflow");

	/* Once the registration table overflows, libc can accept a handler that the
	 * registry cannot see. The only honest per-printer verdict is UNMEASURED. */
	assert(NSExitDumpExpectNamed("overflow_target", overflow_target) == -1);
	/* Expectations are pre-barrier only, so exercise table overflow without making a
	 * new post-barrier claim. */
	for (int i = NSExitDumpCount(); i <= 513; i++)
		NSExitDumpRegisterNamed("overflow_filler", overflow_filler);
	assert(NSExitDumpOverflowCount() > 0);
	assert(NSExitDumpMissingExpectedCount() == -1);

	/* 8. The receipt prints. Its ABSENCE is the "registry never ran" signal, so it must
	 *    be emitted unconditionally, including when there is nothing interesting. */
	NSExitDumpCensus("unit-test");

	printf("test_ns_exit_dumps: OK (intercepted=%d pre_barrier=%d rescued=%d held=%d)\n",
	       NSExitDumpCount(), NSExitDumpPreBarrierCount(), NSExitDumpRanCount(),
	       NSExitDumpNoRescueCount());

	/* Leave via _exit so libc does NOT run post_one/pre_* again -- this test asserts on
	 * counters, and a post-main run would only add noise. */
	fflush(NULL);
	_exit(0);
}
