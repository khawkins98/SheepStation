/*
 * host_helper_supervisor.cpp - Shared process/socket utilities and Unix-socket
 * helper supervisor implementation.
 */
#include "host_helper_supervisor.h"

#if defined(__APPLE__)
#include <crt_externs.h>
#include <mach-o/dyld.h>
#endif

#include <algorithm>
#include <cerrno>
#include <climits>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {

bool is_scrubbed_env_entry(const char *entry) {
	return std::strncmp(entry, "NS_GUEST_AGENT_", 15) == 0 ||
	       std::strncmp(entry, "NS_TESTBENCH_", 13) == 0 ||
	       std::strncmp(entry, "NS_MCP_", 7) == 0;
}

inline void wr_u32_le(uint8_t *p, uint32_t v) {
	std::memcpy(p, &v, sizeof(v));
}

inline uint32_t rd_u32_le(const uint8_t *p) {
	uint32_t v = 0u;
	std::memcpy(&v, p, sizeof(v));
	return v;
}

std::string path_basename(const std::string &path) {
	const size_t slash = path.find_last_of('/');
	return slash == std::string::npos ? path : path.substr(slash + 1u);
}

} // namespace

std::string ns_host_executable_dir() {
#if defined(__APPLE__)
	uint32_t sz = 0;
	_NSGetExecutablePath(nullptr, &sz);
	if (sz == 0) return std::string();
	std::string path(sz, '\0');
	if (_NSGetExecutablePath(&path[0], &sz) != 0) return std::string();
	path.resize(std::strlen(path.c_str()));
	char resolved[PATH_MAX];
	if (::realpath(path.c_str(), resolved)) path = resolved;
	const size_t slash = path.find_last_of('/');
	return slash == std::string::npos ? std::string() : path.substr(0, slash);
#elif defined(__linux__)
	char buf[PATH_MAX];
	const ssize_t n = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1u);
	if (n <= 0 || static_cast<size_t>(n) >= sizeof(buf) - 1u) return std::string();
	buf[n] = '\0';
	std::string path(buf);
	const size_t slash = path.find_last_of('/');
	return slash == std::string::npos ? std::string() : path.substr(0, slash);
#else
	return std::string();
#endif
}

bool ns_host_set_cloexec(int fd) {
	const int flags = ::fcntl(fd, F_GETFD, 0);
	if (flags < 0) return false;
	return ::fcntl(fd, F_SETFD, flags | FD_CLOEXEC) == 0;
}

bool ns_host_set_nonblock(int fd) {
	const int flags = ::fcntl(fd, F_GETFL, 0);
	if (flags < 0) return false;
	return ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

void ns_host_set_nosigpipe(int fd) {
#if defined(SO_NOSIGPIPE)
	int one = 1;
	::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#else
	(void)fd;
#endif
}

bool ns_host_wait_pid_reap_bounded(pid_t pid, int timeout_ms, bool kill_now) {
	if (pid <= 0) return true;
	if (timeout_ms < 0) timeout_ms = 0;
	if (kill_now) ::kill(pid, SIGKILL);
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
	while (true) {
		int status = 0;
		const pid_t r = ::waitpid(pid, &status, WNOHANG);
		if (r == pid || (r < 0 && errno == ECHILD)) return true;
		if (r < 0 && errno == EINTR) continue;
		if (std::chrono::steady_clock::now() >= deadline) {
			::kill(pid, SIGKILL);
			/* Blocking reap after SIGKILL so zero zombies/orphans remain. */
			while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
			return true;
		}
		::usleep(2000);
	}
}

bool ns_host_send_all_deadline(int fd, const uint8_t *buf, size_t len,
                               std::chrono::steady_clock::time_point deadline) {
	size_t sent = 0;
#if defined(MSG_NOSIGNAL)
	const int send_flags = MSG_NOSIGNAL;
#else
	const int send_flags = 0;
#endif
	while (sent < len) {
		const auto now = std::chrono::steady_clock::now();
		if (now >= deadline) return false;
		const auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
		struct pollfd pfd {};
		pfd.fd = fd;
		pfd.events = POLLOUT;
		const int pr = ::poll(&pfd, 1, static_cast<int>(std::max<int64_t>(std::min<int64_t>(rem, 100), 1)));
		if (pr < 0) {
			if (errno == EINTR) continue;
			return false;
		}
		if (pr == 0) continue;
		const ssize_t w = ::send(fd, buf + sent, len - sent, send_flags);
		if (w < 0) {
			if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
			return false;
		}
		if (w == 0) return false;
		sent += static_cast<size_t>(w);
	}
	return true;
}

bool ns_host_recv_all_scm_deadline(int fd, uint8_t *buf, size_t len, int *out_fd,
                                   std::chrono::steady_clock::time_point deadline) {
	if (out_fd) *out_fd = -1;
	size_t got = 0;
	bool got_fd = false;
#if defined(MSG_CMSG_CLOEXEC)
	const int recv_flags = MSG_CMSG_CLOEXEC;
#else
	const int recv_flags = 0;
#endif
	auto close_captured = [&]() {
		if (got_fd && out_fd && *out_fd >= 0) {
			::close(*out_fd);
			*out_fd = -1;
			got_fd = false;
		}
	};

	while (got < len) {
		const auto now = std::chrono::steady_clock::now();
		if (now >= deadline) {
			close_captured();
			return false;
		}
		const auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
		struct pollfd pfd {};
		pfd.fd = fd;
		pfd.events = POLLIN;
		const int pr = ::poll(&pfd, 1, static_cast<int>(std::max<int64_t>(std::min<int64_t>(rem, 100), 1)));
		if (pr < 0) {
			if (errno == EINTR) continue;
			close_captured();
			return false;
		}
		if (pr == 0) continue;

		struct iovec iov {};
		iov.iov_base = buf + got;
		iov.iov_len = len - got;
		alignas(struct cmsghdr) char cmsg_buf[CMSG_SPACE(sizeof(int) * 4)];
		struct msghdr msg {};
		msg.msg_iov = &iov;
		msg.msg_iovlen = 1;
		msg.msg_control = cmsg_buf;
		msg.msg_controllen = sizeof(cmsg_buf);

		const ssize_t r = ::recvmsg(fd, &msg, recv_flags);
		if (r < 0) {
			if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
			close_captured();
			return false;
		}
		if (r == 0) {
			close_captured();
			return false;
		}

		bool cloexec_failed = false;
		for (struct cmsghdr *cm = CMSG_FIRSTHDR(&msg); cm != nullptr; cm = CMSG_NXTHDR(&msg, cm)) {
			if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS) {
				if (cm->cmsg_len < CMSG_LEN(0)) continue;
				const size_t nfds = (cm->cmsg_len - CMSG_LEN(0)) / sizeof(int);
				const unsigned char *data = reinterpret_cast<const unsigned char *>(CMSG_DATA(cm));
				for (size_t i = 0; i < nfds; ++i) {
					int rx_fd = -1;
					std::memcpy(&rx_fd, data + i * sizeof(int), sizeof(int));
					if (rx_fd < 0) continue;
					if (out_fd && !got_fd && !cloexec_failed && !(msg.msg_flags & MSG_CTRUNC)) {
						if (!ns_host_set_cloexec(rx_fd)) {
							::close(rx_fd);
							cloexec_failed = true;
							continue;
						}
						*out_fd = rx_fd;
						got_fd = true;
					} else {
						::close(rx_fd);
					}
				}
			}
		}
		if (cloexec_failed || (msg.msg_flags & MSG_CTRUNC)) {
			close_captured();
			return false;
		}
		got += static_cast<size_t>(r);
	}
	return true;
}

HostUnixHelperSession::~HostUnixHelperSession() {
	shutdown(false);
}

bool HostUnixHelperSession::ensure_running(const HostUnixHelperConfig &cfg, bool *out_restarted) {
	if (out_restarted) *out_restarted = false;

	if (sock_fd_ >= 0 && helper_pid_ > 0) {
		int status = 0;
		pid_t r = 0;
		do {
			r = ::waitpid(helper_pid_, &status, WNOHANG);
		} while (r < 0 && errno == EINTR);
		if (r == helper_pid_ || (r < 0 && errno == ECHILD)) {
			/* Helper exited unexpectedly; clean up stale socket/pid before respawning. */
			::close(sock_fd_);
			sock_fd_ = -1;
			helper_pid_ = -1;
			if (out_restarted) *out_restarted = true;
		} else {
			/* r == 0 (still alive) or unexpected non-ECHILD errno: keep live session. */
			return true;
		}
	}

	if (cfg.helper_bin.empty() || ::access(cfg.helper_bin.c_str(), X_OK) != 0) {
		return false;
	}

	struct sockaddr_un addr {};
	addr.sun_family = AF_UNIX;
	char sock_dir[] = "/tmp/sshlp-XXXXXX";
	if (!::mkdtemp(sock_dir)) {
		return false;
	}
	char sock_path[sizeof(addr.sun_path)];
	sock_path[0] = '\0';
	auto cleanup_sock = [&]() {
		if (sock_path[0] != '\0') {
			::unlink(sock_path);
			sock_path[0] = '\0';
		}
		::rmdir(sock_dir);
	};
	const int path_len = std::snprintf(sock_path, sizeof(sock_path), "%s/h.sock", sock_dir);
	if (path_len <= 0 || static_cast<size_t>(path_len) >= sizeof(addr.sun_path)) {
		sock_path[0] = '\0';
		cleanup_sock();
		return false;
	}

	const int listen_fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
	if (listen_fd < 0) {
		cleanup_sock();
		return false;
	}
	if (!ns_host_set_cloexec(listen_fd)) {
		::close(listen_fd);
		cleanup_sock();
		return false;
	}

	std::memcpy(addr.sun_path, sock_path, static_cast<size_t>(path_len) + 1u);

	const int bind_rc = ::bind(listen_fd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr));
	if (bind_rc != 0 || ::listen(listen_fd, 1) != 0) {
		::close(listen_fd);
		cleanup_sock();
		return false;
	}

	/* Build child environment inheriting parent env with explicit overrides,
	 * scrubbing internal control/nonce variables from the parent environment. */
	std::vector<std::string> env_store;
	std::vector<bool> applied(cfg.env_overrides.size(), false);
#if defined(__APPLE__)
	char **parent_env = *_NSGetEnviron();
#else
	extern char **environ;
	char **parent_env = environ;
#endif
	if (parent_env) {
		for (char **e = parent_env; *e != nullptr; ++e) {
			if (is_scrubbed_env_entry(*e)) {
				continue;
			}
			bool overridden = false;
			for (size_t i = 0; i < cfg.env_overrides.size(); ++i) {
				const std::string &k = cfg.env_overrides[i].first;
				if (std::strncmp(*e, k.c_str(), k.size()) == 0 && (*e)[k.size()] == '=') {
					env_store.emplace_back(k + "=" + cfg.env_overrides[i].second);
					applied[i] = true;
					overridden = true;
					break;
				}
			}
			if (!overridden) env_store.emplace_back(*e);
		}
	}
	for (size_t i = 0; i < cfg.env_overrides.size(); ++i) {
		if (!applied[i]) {
			env_store.emplace_back(cfg.env_overrides[i].first + "=" + cfg.env_overrides[i].second);
		}
	}
	std::vector<char *> envp;
	envp.reserve(env_store.size() + 1u);
	for (std::string &s : env_store) envp.push_back(&s[0]);
	envp.push_back(nullptr);

	std::string arg0 = cfg.argv0.empty() ? path_basename(cfg.helper_bin) : cfg.argv0;
	std::string sock_arg(sock_path);
	std::string pid_arg = std::to_string(static_cast<long>(::getpid()));
	std::string flag_sock("--sock");
	std::string flag_pid("--parent-pid");
	std::vector<std::string> extra_copy = cfg.extra_args;

	std::vector<char *> argv;
	argv.reserve(6u + extra_copy.size());
	argv.push_back(&arg0[0]);
	argv.push_back(&flag_sock[0]);
	argv.push_back(&sock_arg[0]);
	argv.push_back(&flag_pid[0]);
	argv.push_back(&pid_arg[0]);
	for (std::string &a : extra_copy) argv.push_back(&a[0]);
	argv.push_back(nullptr);

	posix_spawn_file_actions_t fa;
	if (::posix_spawn_file_actions_init(&fa) != 0) {
		::close(listen_fd);
		cleanup_sock();
		return false;
	}
	bool spawn_setup_ok =
	    (::posix_spawn_file_actions_addopen(&fa, STDIN_FILENO, "/dev/null", O_RDONLY, 0) == 0);

	const posix_spawnattr_t *attrp = nullptr;
#if defined(POSIX_SPAWN_CLOEXEC_DEFAULT) || defined(POSIX_SPAWN_SETSIGMASK)
	posix_spawnattr_t attr;
	bool attr_inited = false;
	if (spawn_setup_ok) {
		if (::posix_spawnattr_init(&attr) == 0) {
			attr_inited = true;
			short spawn_flags = 0;
#if defined(POSIX_SPAWN_CLOEXEC_DEFAULT)
			spawn_flags = static_cast<short>(spawn_flags | POSIX_SPAWN_CLOEXEC_DEFAULT);
#endif
#if defined(POSIX_SPAWN_SETSIGMASK)
			/* ns_term_route.h blocks SIGTERM process-wide on macOS, and posix_spawn
			 * does not run pthread_atfork handlers. Unmask SIGTERM in the child mask
			 * so spawned helpers still respond to process-group SIGTERM. */
			sigset_t spawn_sigmask;
			if (::pthread_sigmask(SIG_SETMASK, nullptr, &spawn_sigmask) != 0 ||
			    sigdelset(&spawn_sigmask, SIGTERM) != 0 ||
			    ::posix_spawnattr_setsigmask(&attr, &spawn_sigmask) != 0) {
				spawn_setup_ok = false;
			} else {
				spawn_flags = static_cast<short>(spawn_flags | POSIX_SPAWN_SETSIGMASK);
			}
#endif
			if (spawn_setup_ok && ::posix_spawnattr_setflags(&attr, spawn_flags) == 0) {
				attrp = &attr;
			} else {
				spawn_setup_ok = false;
			}
#if defined(POSIX_SPAWN_CLOEXEC_DEFAULT)
			if (spawn_setup_ok && ::fcntl(STDOUT_FILENO, F_GETFD, 0) >= 0 &&
			    ::posix_spawn_file_actions_addinherit_np(&fa, STDOUT_FILENO) != 0) {
				spawn_setup_ok = false;
			}
			if (spawn_setup_ok && ::fcntl(STDERR_FILENO, F_GETFD, 0) >= 0 &&
			    ::posix_spawn_file_actions_addinherit_np(&fa, STDERR_FILENO) != 0) {
				spawn_setup_ok = false;
			}
#endif
		} else {
			spawn_setup_ok = false;
		}
	}
#endif

	pid_t child = -1;
	int sp_rc = EINVAL;
	if (spawn_setup_ok) {
		sp_rc = ::posix_spawn(&child, cfg.helper_bin.c_str(), &fa, attrp, argv.data(), envp.data());
	}
#if defined(POSIX_SPAWN_CLOEXEC_DEFAULT) || defined(POSIX_SPAWN_SETSIGMASK)
	if (attr_inited) ::posix_spawnattr_destroy(&attr);
#endif
	::posix_spawn_file_actions_destroy(&fa);
	if (!spawn_setup_ok || sp_rc != 0 || child <= 0) {
		::close(listen_fd);
		cleanup_sock();
		return false;
	}

	const int connect_ms = cfg.connect_timeout_ms > 0 ? cfg.connect_timeout_ms : 10000;
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(connect_ms);
	int client_fd = -1;
	bool child_reaped = false;
	while (std::chrono::steady_clock::now() < deadline) {
		int status = 0;
		pid_t wr = 0;
		do {
			wr = ::waitpid(child, &status, WNOHANG);
		} while (wr < 0 && errno == EINTR);
		if (wr == child || (wr < 0 && errno == ECHILD)) {
			child_reaped = true;
			break; /* exited before connecting */
		}

		struct pollfd pfd {};
		pfd.fd = listen_fd;
		pfd.events = POLLIN;
		const int pr = ::poll(&pfd, 1, 50);
		if (pr > 0 && (pfd.revents & POLLIN)) {
			const int fd = ::accept(listen_fd, nullptr, nullptr);
			if (fd >= 0) {
#if defined(LOCAL_PEERPID)
				pid_t peer_pid = -1;
				socklen_t plen = sizeof(peer_pid);
				if (::getsockopt(fd, SOL_LOCAL, LOCAL_PEERPID, &peer_pid, &plen) != 0 ||
				    plen != sizeof(peer_pid) || peer_pid != child) {
					::close(fd);
					continue;
				}
#elif defined(__linux__) && defined(SO_PEERCRED)
				struct ucred cred {};
				socklen_t clen = sizeof(cred);
				if (::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &clen) != 0 ||
				    clen != sizeof(cred) || cred.pid != child) {
					::close(fd);
					continue;
				}
#endif
				client_fd = fd;
				break;
			}
		}
	}

	::close(listen_fd);
	cleanup_sock();

	if (client_fd < 0) {
		if (!child_reaped) {
			ns_host_wait_pid_reap_bounded(child, 200, true);
		}
		return false;
	}

	if (!ns_host_set_cloexec(client_fd)) {
		::close(client_fd);
		if (!child_reaped) {
			ns_host_wait_pid_reap_bounded(child, 200, true);
		}
		return false;
	}
	ns_host_set_nosigpipe(client_fd);
	sock_fd_ = client_fd;
	helper_pid_ = child;
	max_payload_bytes_ = cfg.max_payload_bytes > 0u ? cfg.max_payload_bytes : 65536u;
	ipc_timeout_ms_ = cfg.ipc_timeout_ms > 0 ? cfg.ipc_timeout_ms : 15000;
	shutdown_msg_type_ = cfg.shutdown_msg_type;
	graceful_reap_ms_ = cfg.graceful_reap_ms > 0 ? cfg.graceful_reap_ms : 1500;
	kill_reap_ms_ = cfg.kill_reap_ms > 0 ? cfg.kill_reap_ms : 100;
	return true;
}

bool HostUnixHelperSession::send_req_recv_rsp(uint32_t msg_type, const void *req, uint32_t req_len,
                                              uint32_t &out_rsp_type, uint8_t *rsp_buf, uint32_t rsp_cap,
                                              uint32_t &out_rsp_len, int *out_fd,
                                              uint32_t max_payload_bytes,
                                              int timeout_ms) {
	if (out_fd) *out_fd = -1;
	out_rsp_type = 0u;
	out_rsp_len = 0u;
	if (sock_fd_ < 0) return false;

	const uint32_t eff_max = max_payload_bytes > 0u ? max_payload_bytes : max_payload_bytes_;
	if (req_len > eff_max) return false;
	if (req_len > 0u && !req) return false;
	if (rsp_cap > 0u && !rsp_buf) return false;

	const int eff_timeout_ms = timeout_ms > 0 ? timeout_ms : ipc_timeout_ms_;
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(eff_timeout_ms);

	uint8_t hdr[8];
	wr_u32_le(hdr, req_len);
	wr_u32_le(hdr + 4, msg_type);

	if (!ns_host_send_all_deadline(sock_fd_, hdr, sizeof(hdr), deadline)) return false;
	if (req_len > 0u &&
	    !ns_host_send_all_deadline(sock_fd_, static_cast<const uint8_t *>(req), req_len, deadline)) {
		return false;
	}

	int rx_fd = -1;
	if (!ns_host_recv_all_scm_deadline(sock_fd_, hdr, sizeof(hdr), &rx_fd, deadline)) {
		if (rx_fd >= 0) ::close(rx_fd);
		return false;
	}

	const uint32_t rsp_len = rd_u32_le(hdr);
	out_rsp_type = rd_u32_le(hdr + 4);
	if (rsp_len > eff_max || rsp_len > rsp_cap) {
		if (rx_fd >= 0) ::close(rx_fd);
		return false;
	}

	if (rsp_len > 0u) {
		if (!ns_host_recv_all_scm_deadline(sock_fd_, rsp_buf, rsp_len,
		                                    rx_fd >= 0 ? nullptr : &rx_fd, deadline)) {
			if (rx_fd >= 0) ::close(rx_fd);
			return false;
		}
	}

	out_rsp_len = rsp_len;
	if (out_fd) {
		*out_fd = rx_fd;
	} else if (rx_fd >= 0) {
		::close(rx_fd);
	}
	return true;
}

void HostUnixHelperSession::shutdown(bool try_graceful) {
	if (try_graceful && sock_fd_ >= 0 && shutdown_msg_type_ != 0u) {
		uint32_t rsp_type = 0u, rsp_len = 0u;
		uint8_t rsp[16] = {};
		const int graceful_timeout_ms = graceful_reap_ms_ > 0 ? graceful_reap_ms_ : 1500;
		(void)send_req_recv_rsp(shutdown_msg_type_, nullptr, 0u,
		                        rsp_type, rsp, sizeof(rsp), rsp_len, nullptr,
		                        0u, graceful_timeout_ms);
	}
	if (sock_fd_ >= 0) {
		::close(sock_fd_);
		sock_fd_ = -1;
	}
	if (helper_pid_ > 0) {
		ns_host_wait_pid_reap_bounded(helper_pid_,
		                              try_graceful ? graceful_reap_ms_ : kill_reap_ms_,
		                              !try_graceful);
		helper_pid_ = -1;
	}
}
