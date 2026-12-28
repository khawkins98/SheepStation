/*
 * host_helper_supervisor.h - Shared process/socket utilities and Unix-socket
 * helper supervisor for host services.
 *
 * Manages a lazily spawned child over a private 0700 Unix domain socket with
 * LOCAL_PEERPID (macOS) or SO_PEERCRED (Linux) verification, SIGTERM unmasked
 * via POSIX_SPAWN_SETSIGMASK (matching ns_term_route.h), FD_CLOEXEC enforced
 * on received SCM_RIGHTS FDs (via MSG_CMSG_CLOEXEC when defined plus fcntl),
 * bounded reaping, and framed [u32 len_le][u32 type_le] IPC with optional
 * SCM_RIGHTS fd passing.
 *
 * Platform note: default close-on-exec isolation of inherited parent FDs uses
 * POSIX_SPAWN_CLOEXEC_DEFAULT + posix_spawn_file_actions_addinherit_np, which
 * is macOS/BSD-only. If Linux helpers are added later, they will need
 * close_range() or /proc/self/fd closing in a follow-up.
 *
 * Stateless process/socket helpers may also be reused by sandboxed workers
 * that keep their own per-session socketpair + exec isolation.
 */
#ifndef HOST_HELPER_SUPERVISOR_H
#define HOST_HELPER_SUPERVISOR_H

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <sys/types.h>
#include <utility>
#include <vector>

std::string ns_host_executable_dir();
bool ns_host_set_cloexec(int fd);
bool ns_host_set_nonblock(int fd);
void ns_host_set_nosigpipe(int fd);
bool ns_host_wait_pid_reap_bounded(pid_t pid, int timeout_ms, bool kill_now);

bool ns_host_send_all_deadline(int fd, const uint8_t *buf, size_t len,
                               std::chrono::steady_clock::time_point deadline);

/* Receives exactly len bytes from fd before deadline, capturing at most one
 * SCM_RIGHTS fd into *out_fd (closing any extra fds). On MSG_CTRUNC or failure,
 * closes any received fd and sets *out_fd = -1. */
bool ns_host_recv_all_scm_deadline(int fd, uint8_t *buf, size_t len, int *out_fd,
                                   std::chrono::steady_clock::time_point deadline);

struct HostUnixHelperConfig {
	std::string helper_bin;        /* path to executable */
	std::string argv0;             /* optional argv[0]; defaults to basename(helper_bin) */
	std::vector<std::string> extra_args;
	std::vector<std::pair<std::string, std::string>> env_overrides;
	uint32_t max_payload_bytes = 65536u;
	int connect_timeout_ms = 10000;
	int ipc_timeout_ms = 15000;
	int graceful_reap_ms = 1500;
	int kill_reap_ms = 100;
	uint32_t shutdown_msg_type = 0u; /* 0 skips sending a graceful shutdown frame */
};

class HostUnixHelperSession {
public:
	HostUnixHelperSession() = default;
	~HostUnixHelperSession();

	HostUnixHelperSession(const HostUnixHelperSession &) = delete;
	HostUnixHelperSession &operator=(const HostUnixHelperSession &) = delete;

	/* Ensures a live helper child is running and connected.
	 * If a previous child exited unexpectedly, cleans up its state and sets
	 * *out_restarted = true (even if respawning fails, so callers drop stale state). */
	bool ensure_running(const HostUnixHelperConfig &cfg, bool *out_restarted = nullptr);

	bool is_connected() const { return sock_fd_ >= 0; }
	int32_t helper_pid() const { return static_cast<int32_t>(helper_pid_); }

	/* Sends framed [u32 len_le][u32 type_le][req] and receives response frame
	 * with optional SCM_RIGHTS fd. On false (transport or framing error), the
	 * socket may be desynchronized and callers must call shutdown(false). */
	bool send_req_recv_rsp(uint32_t msg_type, const void *req, uint32_t req_len,
	                       uint32_t &out_rsp_type, uint8_t *rsp_buf, uint32_t rsp_cap,
	                       uint32_t &out_rsp_len, int *out_fd,
	                       uint32_t max_payload_bytes = 0u,
	                       int timeout_ms = 0);

	void shutdown(bool try_graceful);

private:
	pid_t helper_pid_ = -1;
	int sock_fd_ = -1;
	uint32_t max_payload_bytes_ = 65536u;
	int ipc_timeout_ms_ = 15000;
	uint32_t shutdown_msg_type_ = 0u;
	int graceful_reap_ms_ = 1500;
	int kill_reap_ms_ = 100;
};

#endif /* HOST_HELPER_SUPERVISOR_H */
