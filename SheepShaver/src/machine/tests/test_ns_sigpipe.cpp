/* ns_sigpipe.h: the engine outlives the reader of its log pipe, its writers do not spin on
 * EPIPE, and the programs it starts still get the default SIGPIPE action.
 *
 * Does not cover the real emulator beyond checking that main() installs this first. */
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <fstream>
#include <iterator>
#include <string>

#include "../../include/ns_sigpipe.h"

static int failures = 0;
#define CHECK(cond, what) do { if (!(cond)) { fprintf(stderr, "FAIL %s\n", what); ++failures; } } while (0)

static int wait_status(pid_t pid)
{
	int st = 0;
	while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
	return st;
}

/* Logs to a pipe whose reader has gone, starting from the SIGPIPE default Rust leaves. */
static int log_to_broken_pipe(bool install)
{
	int log[2];
	if (pipe(log) != 0) return -1;
	const pid_t pid = fork();
	if (pid == 0) {
		signal(SIGPIPE, SIG_DFL);
		if (install)
			ns_sigpipe_ignore_install();
		alarm(20);      /* a writer that spins on EPIPE ends here, not never */
		dup2(log[1], STDERR_FILENO);
		dup2(log[1], STDOUT_FILENO);
		close(log[0]);
		close(log[1]);
		for (int i = 0; i < 20000; ++i) {
			fprintf(stderr, "log line %d\n", i);
			printf("log line %d\n", i);
		}
		fflush(stdout);
		errno = 0;
		const ssize_t n = write(STDERR_FILENO, "x", 1);
		_exit(n < 0 && errno == EPIPE ? 0 : 1);
	}
	close(log[0]);
	close(log[1]);
	return wait_status(pid);
}

/* A shell started the way the engine starts one raises SIGPIPE on itself. */
static int exec_child_after_install(void)
{
	const pid_t pid = fork();
	if (pid == 0) {
		ns_sigpipe_ignore_install();
		const pid_t child = fork();
		if (child == 0) {
			execl("/bin/sh", "sh", "-c", "kill -PIPE $$; exit 3", (char *)NULL);
			_exit(4);
		}
		const int st = wait_status(child);
		_exit(WIFSIGNALED(st) ? WTERMSIG(st) : 100 + WEXITSTATUS(st));
	}
	const int st = wait_status(pid);
	return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static bool main_installs_first(void)
{
	std::ifstream in("../Unix/main_unix.cpp");
	const std::string src((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	const std::string head = "\nint main(int argc, char **argv)\n{\n";
	const size_t at = src.find(head);
	if (at == std::string::npos) return false;
	return src.compare(at + head.size(), strlen("\tns_sigpipe_ignore_install();"),
	                   "\tns_sigpipe_ignore_install();") == 0;
}

int main()
{
	const int control = log_to_broken_pipe(false);
	CHECK(WIFSIGNALED(control) && WTERMSIG(control) == SIGPIPE,
	      "control: without the install a lost log reader kills the process");
	const int kept = log_to_broken_pipe(true);
	CHECK(WIFEXITED(kept) && WEXITSTATUS(kept) == 0,
	      "installed: logging to a lost reader fails with EPIPE and returns");
	CHECK(exec_child_after_install() == SIGPIPE, "exec'd child gets the default SIGPIPE action");
	CHECK(main_installs_first(), "main() installs it as its first statement");
	if (failures) {
		fprintf(stderr, "test_ns_sigpipe: %d failure(s)\n", failures);
		return 1;
	}
	printf("test_ns_sigpipe: PASS\n");
	return 0;
}
