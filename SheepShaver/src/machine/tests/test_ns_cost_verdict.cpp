/*
 *  test_ns_cost_verdict.cpp -- unit tests for ns_cost::judge() QoS-clamp scoring (#219).
 *
 *  Verifies:
 *   1. Within-budget measurements score COST_PASS regardless of QoS state.
 *   2. Over-budget measurements on a quiet, steady, unclamped thread score COST_FAIL.
 *   3. On Darwin, when Mach thread_info base_priority <= 20 (e.g. under
 *      `taskpolicy -c utility`), over-budget measurements on a quiet, steady host
 *      score COST_UNMEASURED with an ADVISORY UNMEASURED diagnostic instead of COST_FAIL.
 */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <sys/wait.h>
#endif

#include "test_ns_cost_verdict.h"

static ns_cost::Verdict capture_judge(const char *test, const char *what, bool within,
                                      const char *measured, double spread,
                                      char *out, size_t out_sz)
{
    FILE *tmp = tmpfile();
    assert(tmp != NULL);
    fflush(stdout);
    int saved = dup(STDOUT_FILENO);
    assert(saved >= 0);
    assert(dup2(fileno(tmp), STDOUT_FILENO) >= 0);
    ns_cost::Verdict v = ns_cost::judge(test, what, within, measured, spread);
    fflush(stdout);
    assert(dup2(saved, STDOUT_FILENO) >= 0);
    close(saved);
    rewind(tmp);
    size_t n = fread(out, 1, out_sz - 1, tmp);
    out[n] = '\0';
    fclose(tmp);
    return v;
}

int main(int argc, char **argv)
{
    const bool child_mode = (argc > 1 && strcmp(argv[1], "--clamped-child") == 0);
    /* Force load1 <= limit so host_load().quiet is true even on a busy CI/dev host. */
    setenv("NS_COST_BENCH_LOAD1_MAX", "100000", 1);

    char buf[1024];
    ns_cost::Verdict pass_v = capture_judge("test_ns_cost_verdict", "(<5 ns/tick)",
                                            true, "0.50 ns", 1.0, buf, sizeof buf);
    assert(pass_v == ns_cost::COST_PASS);
    assert(strstr(buf, "OK (0.50 ns)") != NULL);

    ns_cost::ThreadQos q = ns_cost::thread_qos();
    ns_cost::Verdict over_v = capture_judge("test_ns_cost_verdict", "(<5 ns/tick)",
                                            false, "9.99 ns", 1.0, buf, sizeof buf);
    if (q.clamped) {
        assert(q.base_priority >= 0 && q.base_priority <= 20);
        assert(over_v == ns_cost::COST_UNMEASURED);
        assert(strstr(buf, "ADVISORY UNMEASURED:") != NULL);
        assert(strstr(buf, "thread QoS clamped") != NULL);
        if (child_mode) {
            printf("CHILD_OK base_priority=%d verdict=COST_UNMEASURED\n", q.base_priority);
            return 0;
        }
        printf("test_ns_cost_verdict: clamped host (base_priority=%d <= 20) -> COST_UNMEASURED: OK\n",
               q.base_priority);
        printf("ALL PASS\n");
        return 0;
    }

    assert(!child_mode);
    assert(over_v == ns_cost::COST_FAIL);
    assert(strstr(buf, "OVER BUDGET on a quiet host") != NULL);

#if defined(__APPLE__)
    int pfd[2];
    assert(pipe(pfd) == 0);
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        close(pfd[0]);
        dup2(pfd[1], STDOUT_FILENO);
        dup2(pfd[1], STDERR_FILENO);
        close(pfd[1]);
        execlp("taskpolicy", "taskpolicy", "-c", "utility", argv[0], "--clamped-child", (char *)NULL);
        _exit(127);
    }
    close(pfd[1]);
    char child_out[1024];
    size_t total = 0;
    while (total + 1 < sizeof child_out) {
        ssize_t r = read(pfd[0], child_out + total, sizeof child_out - 1 - total);
        if (r <= 0) break;
        total += (size_t)r;
    }
    child_out[total] = '\0';
    close(pfd[0]);
    int status = 0;
    assert(waitpid(pid, &status, 0) == pid);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    assert(strstr(child_out, "CHILD_OK") != NULL);
    assert(strstr(child_out, "verdict=COST_UNMEASURED") != NULL);
    printf("test_ns_cost_verdict: unclamped (pri=%d -> COST_FAIL) and utility child (%s) -> COST_UNMEASURED: OK\n",
           q.base_priority, child_out);
#else
    printf("test_ns_cost_verdict: unclamped -> COST_FAIL: OK (non-Darwin)\n");
#endif
    printf("ALL PASS\n");
    return 0;
}
