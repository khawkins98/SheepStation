/*
 *  ns_term_route.h - take SIGTERM on a dedicated thread, then end the process by SIGTERM (#2958)
 *
 *  WHY (technical).  The CPU thread (the main thread on Unix) owns the Mach exception port and
 *  takes routine, serviced EXC_BAD_ACCESS faults: it sends an exception message and waits for
 *  the handler thread's reply (sigsegv.cpp, thread_set_exception_ports on that thread only).
 *  With SIGTERM left at its default action, the kernel may pick that thread to take the signal.
 *  An offline model with the same port arrangement (#2958) then dies of SIGBUS instead of
 *  SIGTERM in 7.8% of trials at about 1k faults/s and 29% at about 30k, while ending the process
 *  from a thread that never faults gave 0/1000. Our reading (SUSPECTED, not traced in the
 *  kernel): the termination aborts the CPU thread's in-flight exception RPC, the unanswered
 *  fault is converted to SIGBUS, and that wins over SIGTERM as the recorded cause of death.
 *
 *  WHY (plain).  Roughly 1-2% of harness timeouts ended "crashed with SIGBUS in JIT code"
 *  instead of "stopped by SIGTERM". The guest was fine; the stop itself raced the emulator's
 *  normal fault servicing and was reported as a crash.
 *
 *  WHAT THIS DOES.  ns_term_route_install() blocks SIGTERM process-wide (so every later thread,
 *  including the CPU and exception-handler threads, inherits the block) and starts one thread
 *  that waits for it with sigwait(). On SIGTERM that thread restores the default action,
 *  unblocks SIGTERM for ITSELF only and directs the signal at itself. The process therefore
 *  still dies BY SIGTERM: a parent's wait status is WIFSIGNALED with WTERMSIG 15, exactly as
 *  before, so a shell still sees 143, Python's returncode is still -15, and no atexit handler,
 *  exit dump, PRAM save or Quit() teardown runs, also as before.
 *
 *  WHY NOT UNWIND THE CPU FIRST.  The existing unwind request (RequestHostForceQuit ->
 *  SPCFLAG_CPU_EXEC_RETURN) is the same flag that ends a NESTED execute() (an EmulOp running a
 *  68k routine). Raised from another thread it can end the innermost level early, so host code
 *  resumes as if that routine had returned: a real fault is possible, which is the outcome this
 *  change exists to remove, and the outer loop keeps running. The unwind also leads to Quit(),
 *  which saves PRAM and runs every exit dump: that would change what a TERM'd run persists and
 *  prints. Ending the process from a thread that never takes serviced faults does not need the
 *  CPU stopped first; the model's never-told arm measures exactly that.
 *
 *  BOUND.  Nothing here waits for the CPU. Between sigwait() returning and the process ending,
 *  the thread makes only write(2), sigaction, pthread_sigmask and pthread_kill calls: no stdio,
 *  no malloc, no lock that a running or wedged CPU thread could hold. A TERM therefore ends the
 *  process as promptly as the old default action did, and the wrapper's TERM-to-KILL grace is
 *  untouched.
 *
 *  WHAT IT DOES NOT ESTABLISH OR COVER.
 *   - That the archived exit-138 deaths are this race: the mechanism is VERIFIED in the model
 *     and SUSPECTED for the emulator.
 *   - Other default-action signals still go to any thread, DELIBERATELY for SIGINT and
 *     SIGQUIT (#2974). In the #2974 copy of the model the race is signal-specific, not only
 *     thread-specific: aimed AT the faulting thread, default-action SIGTERM gave SIGBUS in
 *     18/40 and 20/30 trials, SIGALRM 20/40 and SIGUSR1 20/40, while SIGINT gave 0/190, SIGQUIT
 *     0/70 and SIGHUP 0/40; sent to the process, SIGTERM 82/150 against SIGINT 0/300 and
 *     SIGQUIT 0/300 (half at about 1k faults/s), same session. So routing INT/QUIT would remove
 *     no measured failure, and would move SIGQUIT's crash report onto this thread. The kernel
 *     reason is not traced; all of this is the model, the emulator is unmeasured. SIGUSR1 and
 *     SIGHUP have handlers in the emulator, nothing sends SIGALRM, and SIGKILL never took this
 *     path (the model shows it safe). A genuine fault in generated code is still a crash.
 *   - A SIGTERM that arrives before main() installs the route takes the default action; no
 *     guest code has run by then.
 *   - Child processes. A blocked signal mask is inherited across fork and exec, so without
 *     care every child would start with SIGTERM blocked and ignore a process-group TERM
 *     (SiliconSheep's killpg, a terminal). Children today: fork()+exec in the tap
 *     net_if_script (shared/Unix/ether_unix.cpp), the long-lived `|command` serial pty shell
 *     (shared/Unix/serial_unix.cpp) and slirp's exec forwards (shared/slirp/misc.c); and
 *     posix_spawn-based libc calls: system() for umount/diskutil eject
 *     (shared/Unix/sys_unix.cpp) and popen() for get_system_info()'s `ioreg`. The fork()
 *     children are covered by a pthread_atfork child handler registered at install
 *     (ns_term_route_atfork_child). posix_spawn does NOT run atfork handlers and keeps the
 *     caller's mask, so the system()/popen() sites wrap the call in NsTermRouteChildScope,
 *     which unblocks SIGTERM on the calling thread for the duration of the call. That is
 *     safe for the race: the calling thread is then inside system()/popen(), not in a Mach
 *     exception RPC, and a TERM taken there still ends the process by SIGTERM (a reviewer's
 *     thread-target experiment, #2971: 0/150 SIGBUS when a non-faulting thread takes it).
 *     A new spawn API (NSTask, a direct posix_spawn) would need the same treatment.
 *   - A thread that later unblocks SIGTERM for itself could take it; none does today
 *     (grep pthread_sigmask/sigprocmask).
 *
 *  RECOGNISING THE RACE IN A CRASH REPORT.  A death by this race reads EXC_BAD_ACCESS (SIGBUS)
 *  on the CPU thread with termination reason "Terminated: 15" (the SIGTERM sender); a genuine
 *  fault reads "Bus error: 10" as its termination reason. ss-slot-boot.sh prints this as
 *  crash_class=term-race|fault|unknown with route=installed|absent|unknown (#2974), keyed on the
 *  report's structured fields (termination code versus the fault's own signal), not this text.
 *
 *  NS_TERM_ROUTE=0 restores the old default action for A/B and rollback. Unset or "1" is the
 *  route. Any other value is refused, so a typo cannot silently run the other arm.
 *  NS_TERM_DUMP and NS_NVRAM_NATIVE_WIRE keep their own sigwait drain (main_unix.cpp
 *  ns_term_dump_drain); this route is installed only when neither is on.
 */

#ifndef NS_TERM_ROUTE_H
#define NS_TERM_ROUTE_H

#include <pthread.h>
#include <signal.h>
#include <string.h>
#include <unistd.h>

enum NsTermRouteMode {
	NS_TERM_ROUTE_ON = 0,       /* default: dedicated thread takes SIGTERM */
	NS_TERM_ROUTE_LEGACY = 1,   /* NS_TERM_ROUTE=0: historical SIG_DFL on every thread */
	NS_TERM_ROUTE_INVALID = 2   /* anything else: the caller refuses to start */
};

static inline NsTermRouteMode ns_term_route_parse(const char *value)
{
	if (value == NULL || value[0] == '\0' || strcmp(value, "1") == 0)
		return NS_TERM_ROUTE_ON;
	if (strcmp(value, "0") == 0)
		return NS_TERM_ROUTE_LEGACY;
	return NS_TERM_ROUTE_INVALID;
}

static inline void ns_term_route_write(const char *msg)
{
	/* write(2), not stdio: the CPU thread may hold the stderr FILE lock at the moment of the
	 * TERM, and this thread must not wait on it. */
	ssize_t r = write(2, msg, strlen(msg));
	(void)r;
}

static void *ns_term_route_thread(void *)
{
	sigset_t set;
	sigemptyset(&set);
	sigaddset(&set, SIGTERM);
	int sig = 0;
	/* sigwait only fails for an invalid set; loop rather than fall through to the kill. */
	while (sigwait(&set, &sig) != 0 || sig != SIGTERM) {}

	/* Ignore SIGPIPE first: if stderr is a pipe whose reader has gone, the receipt write()
	 * raises SIGPIPE, and the process could die of signal 13 instead of SIGTERM, breaking the
	 * status contract. Blocking SIGPIPE on this thread is NOT enough, but not because another
	 * thread takes it: a writer that blocks SIGPIPE gets EPIPE and no other thread takes the
	 * signal (reviewer's rv2971pipe2.c, 0/100). The SIGPIPE instead stays PENDING on this
	 * thread, and when the thread then signals itself with SIGTERM, the pending SIGPIPE won
	 * in 43/100 runs (rv2971pipe3.c, #2971 review; our own fixture saw 0xd the same way).
	 * A process-wide SIG_IGN discards it at once. That is harmless here because the process
	 * ends a few calls later; the write then just fails with EPIPE. */
	struct sigaction ign;
	memset(&ign, 0, sizeof ign);
	ign.sa_handler = SIG_IGN;
	sigemptyset(&ign.sa_mask);
	sigaction(SIGPIPE, &ign, NULL);

	/* One receipt per TERM, so a log shows which route ended the run. */
	ns_term_route_write("[TERM-ROUTE] SIGTERM taken on the dedicated thread; "
	                    "ending the process by SIGTERM\n");

	/* Default action, even if something installed a handler since init_sdl() reset it: a
	 * handler would turn this into "continue running", which is not what the sender asked. */
	struct sigaction sa;
	memset(&sa, 0, sizeof sa);
	sa.sa_handler = SIG_DFL;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGTERM, &sa, NULL);

	/* Unblock for THIS thread only and direct the signal here. Every other thread keeps
	 * SIGTERM blocked, so the kernel cannot deliver it to the faulting CPU thread. */
	pthread_sigmask(SIG_UNBLOCK, &set, NULL);
	pthread_kill(pthread_self(), SIGTERM);

	/* Not expected to be reached: the pending SIGTERM is delivered on return from the call
	 * above. If it ever is, still end the process with the shell-visible status 143, and say
	 * so, because a parent would then see an exit, not a signal death. */
	ns_term_route_write("[TERM-ROUTE] signal self-delivery failed; _exit(143)\n");
	_exit(128 + SIGTERM);
	return NULL;
}

/* fork() child: start with SIGTERM unblocked, as it would have been before the route, so an
 * exec'd child (tap script, serial pty shell, slirp exec) can still be stopped by SIGTERM.
 * Async-signal-safe (pthread_sigmask only). Not run for posix_spawn; see NsTermRouteChildScope. */
static void ns_term_route_atfork_child(void)
{
	sigset_t set;
	sigemptyset(&set);
	sigaddset(&set, SIGTERM);
	pthread_sigmask(SIG_UNBLOCK, &set, NULL);
}

/* True once ns_term_route_install() succeeded. A non-static inline function's static local is
 * one object across all translation units (C++ ODR), so sys_unix.cpp sees main_unix.cpp's
 * value without a separate definition. */
inline volatile sig_atomic_t &ns_term_route_installed()
{
	static volatile sig_atomic_t installed = 0;
	return installed;
}

/* Wrap a posix_spawn-based libc call (system(), popen()) so its child does not inherit the
 * route's blocked SIGTERM: unblocks SIGTERM on the calling thread for the scope and restores
 * the previous mask after. Only while the route is installed; with NS_TERM_DUMP, native wire
 * or NS_TERM_ROUTE=0 it does nothing, so those modes keep their historical behaviour exactly
 * (the drains' children have always inherited the block). */
class NsTermRouteChildScope {
public:
	NsTermRouteChildScope() : active(ns_term_route_installed() != 0)
	{
		if (!active)
			return;
		sigset_t set;
		sigemptyset(&set);
		sigaddset(&set, SIGTERM);
		pthread_sigmask(SIG_UNBLOCK, &set, &saved);
	}
	~NsTermRouteChildScope()
	{
		if (active)
			pthread_sigmask(SIG_SETMASK, &saved, NULL);
	}
private:
	bool active;
	sigset_t saved;
	NsTermRouteChildScope(const NsTermRouteChildScope &);
	NsTermRouteChildScope &operator=(const NsTermRouteChildScope &);
};

/* Must be called from main() before ANY other thread exists, so all of them inherit the
 * block. Returns true when the route is active; false when the thread could not be created,
 * in which case SIGTERM is unblocked again and keeps the historical default action. */
static inline bool ns_term_route_install(void)
{
	sigset_t set;
	sigemptyset(&set);
	sigaddset(&set, SIGTERM);
	pthread_sigmask(SIG_BLOCK, &set, NULL);
	pthread_t t;
	if (pthread_create(&t, NULL, ns_term_route_thread, NULL) == 0) {
		pthread_detach(t);
		pthread_atfork(NULL, NULL, ns_term_route_atfork_child);
		ns_term_route_installed() = 1;
		return true;
	}
	pthread_sigmask(SIG_UNBLOCK, &set, NULL);
	return false;
}

#endif
