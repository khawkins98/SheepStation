#include "printer.h"
#include "printer_policy.h"
#include "printer_runtime.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <spawn.h>
#include <sys/stdio.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace printer {

namespace {

constexpr int kMaxActiveConns = 8;
constexpr int kMaxConcurrentGs = 2;
constexpr size_t kMaxLineBytes = 1024;
constexpr size_t kIoChunkBytes = 16384;
constexpr int kMaxSubcommandIters = 32;
constexpr int kMaxHeaderRepeats = 8;

struct Generation {
	std::atomic<bool> stopping{false};
	std::atomic<int> active_conns{0};
	std::mutex fd_mu;
	std::vector<int> active_fds;

	void register_fd(int fd) {
		std::lock_guard<std::mutex> lk(fd_mu);
		active_fds.push_back(fd);
	}

	void unregister_fd(int fd) {
		std::lock_guard<std::mutex> lk(fd_mu);
		active_fds.erase(std::remove(active_fds.begin(), active_fds.end(), fd), active_fds.end());
	}

	void stop_and_wake_all() {
		stopping.store(true, std::memory_order_release);
		std::vector<int> fds;
		{
			std::lock_guard<std::mutex> lk(fd_mu);
			fds = active_fds;
		}
		for (int fd : fds) {
			shutdown(fd, SHUT_RDWR);
		}
	}
};

struct RuntimeHolder {
	std::mutex mu;
	bool enabled = false;
	LpdConfig cfg;
	std::shared_ptr<Generation> gen;
	std::atomic<uint64_t> job_seq{0};

	std::mutex gs_mu;
	std::condition_variable gs_cv;
	int active_gs = 0;
};

/* Immortal heap-allocated runtime holder so detached workers can never hit
 * static-destructor UAF during process teardown. */
RuntimeHolder &runtime_state()
{
	static RuntimeHolder *holder = new RuntimeHolder();
	return *holder;
}

void set_cloexec(int fd)
{
	int flags = fcntl(fd, F_GETFD, 0);
	if (flags >= 0) fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
}

void set_nonblock(int fd)
{
	int flags = fcntl(fd, F_GETFL, 0);
	if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

bool is_stopping(const std::atomic<bool> *stop_flag)
{
	return stop_flag && stop_flag->load(std::memory_order_acquire);
}

/* Wait until fd is readable before deadline (or stopping). Returns 1 ready, 0 timeout, -1 error. */
int wait_readable_until(int fd, std::chrono::steady_clock::time_point deadline,
                        const std::atomic<bool> *stop_flag)
{
	while (true) {
		if (is_stopping(stop_flag)) return -1;
		const auto now = std::chrono::steady_clock::now();
		if (now >= deadline) return 0;
		const auto rem_ms = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
		int slice = static_cast<int>(rem_ms <= 0 ? 1 : (rem_ms > 250 ? 250 : rem_ms));
		struct pollfd pfd;
		pfd.fd = fd;
		pfd.events = POLLIN;
		pfd.revents = 0;
		int rc = poll(&pfd, 1, slice);
		if (rc < 0) {
			if (errno == EINTR) continue;
			return -1;
		}
		if (rc > 0) {
			if (pfd.revents & (POLLIN | POLLHUP | POLLERR)) return 1;
		}
	}
}

enum class ReadStatus { ok, eof, timeout, io_err, line_too_long };

ReadStatus read_byte_until(int fd, uint8_t &out, std::chrono::steady_clock::time_point deadline,
                           const std::atomic<bool> *stop_flag)
{
	while (true) {
		int ready = wait_readable_until(fd, deadline, stop_flag);
		if (ready == 0) return ReadStatus::timeout;
		if (ready < 0) return ReadStatus::io_err;
		ssize_t n = recv(fd, &out, 1, 0);
		if (n == 1) return ReadStatus::ok;
		if (n == 0) return ReadStatus::eof;
		if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
		return ReadStatus::io_err;
	}
}

/* Read one LF-terminated LPD command/subcommand line under a single overall deadline.
 * Rejects mid-line EOF (RFC 1179 requires LF termination), except pure-NUL trailing
 * padding before EOF (observed live from Mac OS 9.2.2 LaserWriter 8.7.1). */
ReadStatus read_line_until(int fd, std::string &line, std::chrono::steady_clock::time_point deadline,
                           const std::atomic<bool> *stop_flag)
{
	line.clear();
	while (line.size() < kMaxLineBytes) {
		uint8_t b = 0;
		ReadStatus st = read_byte_until(fd, b, deadline, stop_flag);
		if (st != ReadStatus::ok) {
			if (st == ReadStatus::eof && !line.empty()) {
				const bool all_nul = std::all_of(line.begin(), line.end(),
				                                 [](char c) { return c == '\0'; });
				return all_nul ? ReadStatus::eof : ReadStatus::io_err;
			}
			return st;
		}
		line.push_back(static_cast<char>(b));
		if (b == '\n') return ReadStatus::ok;
	}
	return ReadStatus::line_too_long;
}

bool write_all(int fd, const void *buf, size_t len, const std::atomic<bool> *stop_flag)
{
	const uint8_t *p = static_cast<const uint8_t *>(buf);
	size_t off = 0;
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(5000);
	while (off < len) {
		if (is_stopping(stop_flag)) return false;
		ssize_t n = send(fd, p + off, len - off,
#ifdef MSG_NOSIGNAL
		                 MSG_NOSIGNAL
#else
		                 0
#endif
		);
		if (n < 0) {
			if (errno == EINTR) continue;
			if (errno == EAGAIN || errno == EWOULDBLOCK) {
				const auto now = std::chrono::steady_clock::now();
				if (now >= deadline) return false;
				const auto rem_ms = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
				int slice = static_cast<int>(rem_ms <= 0 ? 1 : (rem_ms > 250 ? 250 : rem_ms));
				struct pollfd pfd{fd, POLLOUT, 0};
				int rc = poll(&pfd, 1, slice);
				if (rc < 0 && errno != EINTR) return false;
				continue;
			}
			return false;
		}
		if (n == 0) return false;
		off += static_cast<size_t>(n);
	}
	return true;
}

bool send_ack(int fd, uint8_t code, const std::atomic<bool> *stop_flag)
{
	return write_all(fd, &code, 1, stop_flag);
}

bool write_fd_all(int fd, const uint8_t *buf, size_t len)
{
	size_t off = 0;
	while (off < len) {
		ssize_t n = write(fd, buf + off, len - off);
		if (n < 0) {
			if (errno == EINTR) continue;
			return false;
		}
		if (n == 0) return false;
		off += static_cast<size_t>(n);
	}
	return true;
}

bool mkdir_p(const std::string &dir)
{
	if (dir.empty() || dir[0] != '/') return false;
	struct stat st;
	if (stat(dir.c_str(), &st) == 0) return S_ISDIR(st.st_mode);

	std::string cur = "/";
	size_t pos = 1;
	while (pos <= dir.size()) {
		size_t slash = dir.find('/', pos);
		std::string part = (slash == std::string::npos) ? dir.substr(pos) : dir.substr(pos, slash - pos);
		if (!part.empty()) {
			if (cur.back() != '/') cur.push_back('/');
			cur += part;
			if (mkdir(cur.c_str(), 0755) != 0 && errno != EEXIST) {
				return false;
			}
		}
		if (slash == std::string::npos) break;
		pos = slash + 1;
	}
	return stat(dir.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

std::string strip_crlf(std::string s)
{
	while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
	return s;
}

/* Atomically move tmp_src to dest without overwriting an existing dest.
 * Returns 0 on success, -1 with errno set (EEXIST if dest already exists). */
int publish_move_excl(const std::string &tmp_src, const std::string &dest)
{
#ifdef __APPLE__
	if (renameatx_np(AT_FDCWD, tmp_src.c_str(), AT_FDCWD, dest.c_str(), RENAME_EXCL) == 0) {
		return 0;
	}
	if (errno == EEXIST) return -1;
	/* Fall through on filesystems without RENAME_EXCL support (e.g. SMB/exFAT). */
#endif
	if (link(tmp_src.c_str(), dest.c_str()) == 0) {
		unlink(tmp_src.c_str());
		return 0;
	}
	if (errno == EEXIST) return -1;
	/* Last-resort fallback for filesystems lacking both RENAME_EXCL and hard links. */
	int fd = open(dest.c_str(), O_CREAT | O_EXCL | O_NOFOLLOW | O_WRONLY | O_CLOEXEC, 0644);
	if (fd < 0) return -1;
	close(fd);
	if (rename(tmp_src.c_str(), dest.c_str()) == 0) return 0;
	int saved = errno;
	unlink(dest.c_str());
	errno = saved;
	return -1;
}

/* Atomically publish tmp_src into output_dir under a unique collision-free name
 * "<stem><ext>" / "<stem> 2<ext>" / ... */
std::string publish_unique_file(const std::string &tmp_src, const std::string &output_dir,
                                const std::string &stem, const std::string &ext,
                                uint64_t job_id)
{
	if (!mkdir_p(output_dir)) return {};
	std::string base_dir = output_dir;
	while (base_dir.size() > 1 && base_dir.back() == '/') base_dir.pop_back();

	for (unsigned attempt = 1; attempt <= 9999; ++attempt) {
		const std::string dest = base_dir + "/" + unique_candidate_name(stem, ext, attempt);
		if (publish_move_excl(tmp_src, dest) == 0) return dest;
		if (errno == EEXIST) continue;
		return {};
	}

	for (unsigned extra = 0; extra < 16; ++extra) {
		const std::string suffix = (extra == 0) ? "" : ("-" + std::to_string(extra));
		const std::string fallback = base_dir + "/" + stem + " " +
			std::to_string(static_cast<unsigned long>(getpid())) + "-" +
			std::to_string(job_id) + suffix + ext;
		if (publish_move_excl(tmp_src, fallback) == 0) return fallback;
		if (errno != EEXIST) break;
	}
	return {};
}

bool validate_and_chmod_pdf(const std::string &path, uint64_t max_bytes)
{
	int fd = open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0) return false;
	struct stat st;
	bool ok = (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) &&
	           st.st_size >= 8 && static_cast<uint64_t>(st.st_size) <= max_bytes);
	char hdr[5] = {0};
	if (ok) {
		ssize_t n = read(fd, hdr, sizeof(hdr));
		ok = (n == 5 && std::memcmp(hdr, "%PDF-", 5) == 0);
	}
	if (ok) {
		(void)fchmod(fd, 0644);
	}
	close(fd);
	return ok;
}

std::vector<std::string> build_clean_gs_env()
{
	/* Allowlist only minimal non-Ghostscript environment variables so inherited
	 * GS_OPTIONS / GS_LIB / GS_FONTPATH / GS_DEVICE / DYLD_* cannot alter -dSAFER
	 * or library loading. */
	static const char *kAllowed[] = {"PATH", "HOME", "TMPDIR", "LANG", "LC_ALL"};
	std::vector<std::string> env;
	env.reserve(sizeof(kAllowed) / sizeof(kAllowed[0]));
	for (const char *name : kAllowed) {
		const char *val = getenv(name);
		if (val && *val) {
			env.push_back(std::string(name) + "=" + val);
		}
	}
	return env;
}

enum class GsOutcome { ok, no_converter, timeout, over_cap, aborted, failed };

struct GsSlotGuard {
	RuntimeHolder &holder;
	bool acquired = false;

	GsSlotGuard(RuntimeHolder &h, const std::atomic<bool> *stop_flag) : holder(h) {
		std::unique_lock<std::mutex> lk(holder.gs_mu);
		while (holder.active_gs >= kMaxConcurrentGs && !is_stopping(stop_flag)) {
			holder.gs_cv.wait_for(lk, std::chrono::milliseconds(100));
		}
		if (!is_stopping(stop_flag)) {
			++holder.active_gs;
			acquired = true;
		}
	}

	~GsSlotGuard() {
		if (acquired) {
			{
				std::lock_guard<std::mutex> lk(holder.gs_mu);
				--holder.active_gs;
			}
			holder.gs_cv.notify_one();
		}
	}
};

GsOutcome run_ghostscript(const std::string &gs_path, const std::string &staging_dir,
                          int timeout_ms, uint64_t max_pdf_bytes,
                          const std::atomic<bool> *stop_flag)
{
	if (gs_path.empty()) return GsOutcome::no_converter;

	GsSlotGuard slot(runtime_state(), stop_flag);
	if (!slot.acquired) return GsOutcome::aborted;

	/* Constant filenames inside the private 0700 per-job staging directory prevent
	 * Ghostscript % format-specifier expansion and -/@/| option/pipe injection from
	 * any user-chosen printer_dir path. */
	std::vector<char *> argv;
	argv.push_back(const_cast<char *>(gs_path.c_str()));
	argv.push_back(const_cast<char *>("-P-"));
	argv.push_back(const_cast<char *>("-dSAFER"));
	argv.push_back(const_cast<char *>("-dBATCH"));
	argv.push_back(const_cast<char *>("-dNOPAUSE"));
	argv.push_back(const_cast<char *>("-dQUIET"));
	argv.push_back(const_cast<char *>("-sDEVICE=pdfwrite"));
	argv.push_back(const_cast<char *>("-sOutputFile=out.pdf"));
	argv.push_back(const_cast<char *>("-f"));
	argv.push_back(const_cast<char *>("./in.ps"));
	argv.push_back(nullptr);

	std::vector<std::string> env_storage = build_clean_gs_env();
	std::vector<char *> envp;
	envp.reserve(env_storage.size() + 1);
	for (std::string &kv : env_storage) envp.push_back(const_cast<char *>(kv.c_str()));
	envp.push_back(nullptr);

	const std::string pdf_out_full = staging_dir + "/out.pdf";
	pid_t pid = -1;

#ifdef __APPLE__
	/* posix_spawn with POSIX_SPAWN_CLOEXEC_DEFAULT atomically closes every inherited
	 * FD (even FDs >= 1024 on macOS where _SC_OPEN_MAX = 1048575), avoids multithreaded
	 * fork() hazards in an Objective-C/Metal/SDL3 process, isolates the child process
	 * group, and clears sigmask so SIGTERM is unblocked despite #2958 ns_term_route. */
	posix_spawnattr_t attr;
	posix_spawn_file_actions_t actions;
	if (posix_spawnattr_init(&attr) != 0) return GsOutcome::failed;
	if (posix_spawn_file_actions_init(&actions) != 0) {
		posix_spawnattr_destroy(&attr);
		return GsOutcome::failed;
	}

	short flags = POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_CLOEXEC_DEFAULT;
	sigset_t empty_mask;
	sigemptyset(&empty_mask);
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
	int chdir_rc = posix_spawn_file_actions_addchdir_np(&actions, staging_dir.c_str());
#pragma clang diagnostic pop
	bool spawn_ok = (posix_spawnattr_setflags(&attr, flags) == 0 &&
	                 posix_spawnattr_setpgroup(&attr, 0) == 0 &&
	                 posix_spawnattr_setsigmask(&attr, &empty_mask) == 0 &&
	                 chdir_rc == 0 &&
	                 posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0) == 0 &&
	                 posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0) == 0 &&
	                 posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0) == 0);
	int spawn_rc = spawn_ok ? posix_spawn(&pid, gs_path.c_str(), &actions, &attr, argv.data(), envp.data()) : -1;
	posix_spawn_file_actions_destroy(&actions);
	posix_spawnattr_destroy(&attr);
	if (!spawn_ok || spawn_rc != 0 || pid <= 0) {
		return GsOutcome::failed;
	}
#else
	const char *gs_cstr = gs_path.c_str();
	const char *stage_cstr = staging_dir.c_str();
	char *const *argv_raw = argv.data();
	char *const *envp_raw = envp.data();

	pid = fork();
	if (pid < 0) return GsOutcome::failed;
	if (pid == 0) {
		/* Child: async-signal-safe setup only (no heap allocation). */
		setpgid(0, 0);
		sigset_t empty_mask;
		sigemptyset(&empty_mask);
		sigprocmask(SIG_SETMASK, &empty_mask, nullptr);
		if (chdir(stage_cstr) != 0) _exit(126);
		int devnull = open("/dev/null", O_RDWR);
		if (devnull < 0) _exit(126);
		if (dup2(devnull, STDIN_FILENO) < 0 ||
		    dup2(devnull, STDOUT_FILENO) < 0 ||
		    dup2(devnull, STDERR_FILENO) < 0) {
			_exit(126);
		}
		if (devnull > 2) close(devnull);
		long max_fd = sysconf(_SC_OPEN_MAX);
		if (max_fd < 0 || max_fd > 65536) max_fd = 65536;
		for (int fd = 3; fd < static_cast<int>(max_fd); ++fd) {
			close(fd);
		}
		execve(gs_cstr, argv_raw, envp_raw);
		_exit(127);
	}
	setpgid(pid, pid);
#endif

	const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
	int status = 0;
	GsOutcome kill_reason = GsOutcome::ok;
	bool killed = false;
	while (true) {
		pid_t r = waitpid(pid, &status, WNOHANG);
		if (r == pid) break;
		if (r < 0) {
			if (errno == EINTR) continue;
			return GsOutcome::failed;
		}
		if (is_stopping(stop_flag)) {
			killed = true;
			kill_reason = GsOutcome::aborted;
		} else if (std::chrono::steady_clock::now() >= deadline) {
			killed = true;
			kill_reason = GsOutcome::timeout;
		} else {
			/* Enforce max_pdf_bytes while gs runs to defeat PostScript PDF bombs. */
			struct stat pst;
			if (lstat(pdf_out_full.c_str(), &pst) == 0 && S_ISREG(pst.st_mode) &&
			    pst.st_size > 0 && static_cast<uint64_t>(pst.st_size) > max_pdf_bytes) {
				killed = true;
				kill_reason = GsOutcome::over_cap;
			}
		}
		if (killed) {
			kill(-pid, SIGKILL);
			kill(pid, SIGKILL);
			while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
			break;
		}
		struct timespec ts;
		ts.tv_sec = 0;
		ts.tv_nsec = 20 * 1000 * 1000; /* 20 ms */
		nanosleep(&ts, nullptr);
	}

	if (killed) {
		unlink(pdf_out_full.c_str());
		return kill_reason;
	}
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		unlink(pdf_out_full.c_str());
		return GsOutcome::failed;
	}
	if (!validate_and_chmod_pdf(pdf_out_full, max_pdf_bytes)) {
		unlink(pdf_out_full.c_str());
		return GsOutcome::failed;
	}
	return GsOutcome::ok;
}

int parse_env_int_clamped(const char *name, int def_val, int min_val, int max_val)
{
	const char *v = getenv(name);
	if (!v || !*v) return def_val;
	if (static_cast<unsigned char>(v[0]) < '0' || static_cast<unsigned char>(v[0]) > '9') {
		return def_val;
	}
	errno = 0;
	char *end = nullptr;
	long parsed = std::strtol(v, &end, 10);
	if (errno == ERANGE || !end || *end != '\0') return def_val;
	if (parsed < min_val) return min_val;
	if (parsed > max_val) return max_val;
	return static_cast<int>(parsed);
}

uint64_t parse_env_u64_clamped(const char *name, uint64_t def_val, uint64_t min_val, uint64_t max_val)
{
	const char *v = getenv(name);
	if (!v || !*v) return def_val;
	if (static_cast<unsigned char>(v[0]) < '0' || static_cast<unsigned char>(v[0]) > '9') {
		return def_val;
	}
	errno = 0;
	char *end = nullptr;
	unsigned long long parsed = std::strtoull(v, &end, 10);
	if (errno == ERANGE || !end || *end != '\0') return def_val;
	if (parsed < min_val) return min_val;
	if (parsed > max_val) return max_val;
	return static_cast<uint64_t>(parsed);
}

struct ScopedFd {
	int fd = -1;
	Generation *gen = nullptr;
	ScopedFd(int f, Generation *g) : fd(f), gen(g) {}
	~ScopedFd() { close_now(); }
	void close_now() {
		if (fd >= 0) {
			if (gen) gen->unregister_fd(fd);
			::close(fd);
			fd = -1;
		}
	}
};

JobResult handle_lpd_connection_impl(int raw_fd, const LpdConfig &cfg, uint64_t job_id,
                                     Generation *gen,
                                     const std::function<void(const std::string &)> &log_fn)
{
	ScopedFd sock(raw_fd, gen);
	const int fd = sock.fd;
	const std::atomic<bool> *stop_flag = gen ? &gen->stopping : nullptr;
	JobResult res;
	res.job_id = job_id;
	res.title = "Untitled";

	auto emit_log = [&](const JobResult &r) {
		if (!r.is_job) return;
		if (log_fn) {
			log_fn(r.log_line);
		} else {
			std::fprintf(stderr, "%s\n", r.log_line.c_str());
			std::fflush(stderr);
		}
	};

	const auto conn_start = std::chrono::steady_clock::now();
	const int64_t conn_cap_ms = std::max<int64_t>(
		300000LL, static_cast<int64_t>(cfg.idle_timeout_ms) * 10LL);
	const auto conn_deadline = conn_start + std::chrono::milliseconds(conn_cap_ms);
	auto next_deadline = [&]() {
		auto idle = std::chrono::steady_clock::now() + std::chrono::milliseconds(cfg.idle_timeout_ms);
		return idle < conn_deadline ? idle : conn_deadline;
	};

	std::string cmd_line;
	ReadStatus st = read_line_until(fd, cmd_line, next_deadline(), stop_flag);
	if (st != ReadStatus::ok || cmd_line.empty()) {
		sock.close_now();
		return res;
	}

	const uint8_t opcode = static_cast<uint8_t>(cmd_line[0]);
	const std::string queue = strip_crlf(cmd_line.substr(1));

	/* 0x03 / 0x04: short / long queue state (lpq) */
	if (opcode == 3 || opcode == 4) {
		const char *reply = "SheepStation PDF: ready\nno entries\n";
		write_all(fd, reply, std::strlen(reply), stop_flag);
		sock.close_now();
		return res;
	}

	/* 0x01: print any waiting jobs (no-op) */
	if (opcode == 1) {
		send_ack(fd, 0, stop_flag);
		sock.close_now();
		return res;
	}

	/* 0x05: remove jobs (no-op ack) */
	if (opcode == 5) {
		send_ack(fd, 0, stop_flag);
		sock.close_now();
		return res;
	}

	/* Only 0x02 (receive printer job) proceeds into subcommand loop. */
	if (opcode != 2) {
		send_ack(fd, 1, stop_flag);
		sock.close_now();
		return res;
	}

	if (!send_ack(fd, 0, stop_flag)) {
		sock.close_now();
		return res;
	}

	res.is_job = true;
	ControlFileInfo ctrl_info;
	bool got_control = false;
	bool got_data = false;
	int queue_repeats = 0;
	bool aborted = false;
	std::string fail_status;
	std::string staging_dir;
	std::string tmp_ps_path;
	uint64_t data_bytes = 0;

	auto cleanup_staging = [&]() {
		if (!tmp_ps_path.empty()) {
			unlink(tmp_ps_path.c_str());
			tmp_ps_path.clear();
		}
		if (!staging_dir.empty()) {
			unlink((staging_dir + "/out.pdf").c_str());
			rmdir(staging_dir.c_str());
			staging_dir.clear();
		}
	};

	for (int iter = 0; iter < kMaxSubcommandIters; ++iter) {
		std::string sub_line;
		ReadStatus sst = read_line_until(fd, sub_line, next_deadline(), stop_flag);
		if (sst == ReadStatus::eof) break;
		if (sst == ReadStatus::timeout) {
			fail_status = "timeout";
			break;
		}
		if (sst != ReadStatus::ok) {
			fail_status = is_stopping(stop_flag) ? "aborted" : "io-error";
			break;
		}

		/* Phase 0 live finding: Mac OS 9.2.2 LaserWriter 8.7.1 occasionally emits
		 * a leading 0x00 byte before the 0x03 data subcommand. Skip stray NULs. */
		size_t lead = 0;
		while (lead < sub_line.size() && sub_line[lead] == '\0') ++lead;
		if (lead == sub_line.size()) continue;
		if (lead > 0) sub_line.erase(0, lead);

		const uint8_t scode = static_cast<uint8_t>(sub_line[0]);
		const std::string srest = strip_crlf(sub_line.substr(1));

		if (scode == 1) {
			/* Abort job */
			send_ack(fd, 0, stop_flag);
			aborted = true;
			break;
		}

		if (scode != 2 && scode != 3) {
			send_ack(fd, 1, stop_flag);
			fail_status = "bad-subcommand";
			break;
		}

		uint64_t count = 0;
		std::string name;
		if (!parse_subcommand_header(srest, count, name)) {
			/* Phase 0 + live E2E finding: Mac OS 9.2.2 LaserWriter 8.7.1 can repeat
			 * the initial `0x02 <queue>\n` header multiple times (up to 4x observed
			 * live) before sending subcommands. Ack up to kMaxHeaderRepeats times. */
			if (scode == 2 && !got_control && !got_data &&
			    queue_repeats < kMaxHeaderRepeats && srest == queue) {
				++queue_repeats;
				if (!send_ack(fd, 0, stop_flag)) {
					fail_status = "io-error";
					break;
				}
				continue;
			}
			send_ack(fd, 1, stop_flag);
			fail_status = "bad-header";
			break;
		}

		if (scode == 2) {
			/* Receive control file (at most one per job). */
			if (got_control) {
				send_ack(fd, 1, stop_flag);
				fail_status = "bad-subcommand";
				break;
			}
			if (count > cfg.max_control_bytes) {
				send_ack(fd, 1, stop_flag);
				fail_status = "over-cap";
				break;
			}
			if (!send_ack(fd, 0, stop_flag)) {
				fail_status = "io-error";
				break;
			}
			std::string ctrl_buf;
			ctrl_buf.reserve(static_cast<size_t>(count));
			uint64_t rem = count;
			std::vector<uint8_t> chunk(kIoChunkBytes);
			while (rem > 0) {
				int ready = wait_readable_until(fd, next_deadline(), stop_flag);
				if (ready == 0) { fail_status = "timeout"; break; }
				if (ready < 0) { fail_status = is_stopping(stop_flag) ? "aborted" : "io-error"; break; }
				size_t want = static_cast<size_t>(rem < chunk.size() ? rem : chunk.size());
				ssize_t n = recv(fd, chunk.data(), want, 0);
				if (n < 0) {
					if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
					fail_status = "io-error";
					break;
				}
				if (n == 0) {
					fail_status = "truncated";
					break;
				}
				ctrl_buf.append(reinterpret_cast<const char *>(chunk.data()), static_cast<size_t>(n));
				rem -= static_cast<uint64_t>(n);
			}
			if (!fail_status.empty()) break;

			/* RFC 1179 requires a 1-byte 0x00 trailer after the control file. */
			uint8_t trailer = 0;
			ReadStatus tst = read_byte_until(fd, trailer, next_deadline(), stop_flag);
			if (tst == ReadStatus::timeout) { fail_status = "timeout"; break; }
			if (tst != ReadStatus::ok || trailer != 0) { fail_status = "truncated"; break; }

			ctrl_info = parse_control_file(ctrl_buf);
			got_control = true;
			if (!send_ack(fd, 0, stop_flag)) { fail_status = "io-error"; break; }
		} else {
			/* scode == 3: Receive data file (at most one per job). */
			if (got_data) {
				send_ack(fd, 1, stop_flag);
				fail_status = "bad-subcommand";
				break;
			}
			if (count > cfg.max_job_bytes) {
				send_ack(fd, 1, stop_flag);
				fail_status = "over-cap";
				break;
			}
			if (!mkdir_p(cfg.output_dir)) {
				send_ack(fd, 1, stop_flag);
				fail_status = "dir-unwritable";
				break;
			}
			std::string base_dir = cfg.output_dir;
			while (base_dir.size() > 1 && base_dir.back() == '/') base_dir.pop_back();
			std::string tmpl = base_dir + "/.sheepstation-job-XXXXXX";
			std::vector<char> tmpl_buf(tmpl.begin(), tmpl.end());
			tmpl_buf.push_back('\0');
			char *created_dir = mkdtemp(tmpl_buf.data());
			if (!created_dir) {
				send_ack(fd, 1, stop_flag);
				fail_status = "dir-unwritable";
				break;
			}
			staging_dir = created_dir;
			tmp_ps_path = staging_dir + "/in.ps";
			int ps_fd = open(tmp_ps_path.c_str(),
			                 O_CREAT | O_EXCL | O_NOFOLLOW | O_WRONLY | O_CLOEXEC, 0600);
			if (ps_fd < 0) {
				tmp_ps_path.clear();
				send_ack(fd, 1, stop_flag);
				fail_status = "dir-unwritable";
				break;
			}
			if (!send_ack(fd, 0, stop_flag)) {
				close(ps_fd);
				fail_status = "io-error";
				break;
			}

			std::vector<uint8_t> chunk(kIoChunkBytes);
			data_bytes = 0;
			const bool eof_delimited = (count == 0);
			uint64_t rem = count;
			/* Live E2E finding: LaserWriter 8.7.1 can also emit a duplicate copy of
			 * the exact `0x03 <count> <name>\n` header immediately before the PS body
			 * and wait for another 0x00 ACK. Only buffer while data_bytes == 0 and
			 * incoming bytes remain a prefix of exact_hdr (valid PS starts with '%'). */
			const std::string exact_hdr = (eof_delimited || count >= sub_line.size()) ? sub_line : std::string();
			std::string prefix_buf;
			int data_hdr_repeats = 0;
			auto flush_bytes = [&](const uint8_t *buf, size_t len) -> bool {
				if (len == 0) return true;
				if (data_bytes + static_cast<uint64_t>(len) > cfg.max_job_bytes) {
					fail_status = "over-cap";
					return false;
				}
				if (!write_fd_all(ps_fd, buf, len)) {
					fail_status = "disk-full";
					return false;
				}
				data_bytes += static_cast<uint64_t>(len);
				if (!eof_delimited) rem -= static_cast<uint64_t>(len);
				return true;
			};
			while (eof_delimited || rem > 0) {
				int ready = wait_readable_until(fd, next_deadline(), stop_flag);
				if (ready == 0) { fail_status = "timeout"; break; }
				if (ready < 0) { fail_status = is_stopping(stop_flag) ? "aborted" : "io-error"; break; }
				size_t want = chunk.size();
				if (!eof_delimited && rem < want) want = static_cast<size_t>(rem);
				ssize_t n = recv(fd, chunk.data(), want, 0);
				if (n < 0) {
					if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
					fail_status = "io-error";
					break;
				}
				if (n == 0) {
					if (!prefix_buf.empty()) {
						flush_bytes(reinterpret_cast<const uint8_t *>(prefix_buf.data()), prefix_buf.size());
						prefix_buf.clear();
					}
					if (eof_delimited) break;
					fail_status = "truncated";
					break;
				}
				size_t off = 0;
				const size_t got = static_cast<size_t>(n);
				while (data_bytes == 0 && data_hdr_repeats < kMaxHeaderRepeats &&
				       !exact_hdr.empty() && off < got) {
					prefix_buf.push_back(static_cast<char>(chunk[off++]));
					if (exact_hdr.compare(0, prefix_buf.size(), prefix_buf) != 0) {
						if (!flush_bytes(reinterpret_cast<const uint8_t *>(prefix_buf.data()), prefix_buf.size())) {
							break;
						}
						prefix_buf.clear();
						break;
					}
					if (prefix_buf.size() == exact_hdr.size()) {
						/* Exact repeated 0x03 data header: ACK and stay at offset 0. */
						prefix_buf.clear();
						++data_hdr_repeats;
						if (!send_ack(fd, 0, stop_flag)) {
							fail_status = "io-error";
							break;
						}
					}
				}
				if (!fail_status.empty()) break;
				if (off < got) {
					size_t tail = got - off;
					if (!eof_delimited && tail > rem) tail = static_cast<size_t>(rem);
					if (!flush_bytes(chunk.data() + off, tail)) break;
				}
			}
			int close_rc = close(ps_fd);
			if (fail_status.empty() && close_rc != 0) {
				fail_status = "disk-full";
			}
			if (!fail_status.empty()) {
				if (fail_status == "over-cap") send_ack(fd, 1, stop_flag);
				break;
			}

			if (!eof_delimited) {
				uint8_t trailer = 0;
				ReadStatus tst = read_byte_until(fd, trailer, next_deadline(), stop_flag);
				if (tst == ReadStatus::timeout) { fail_status = "timeout"; break; }
				if (tst != ReadStatus::ok || trailer != 0) { fail_status = "truncated"; break; }
				if (!send_ack(fd, 0, stop_flag)) { fail_status = "io-error"; break; }
			}
			got_data = true;
			if (eof_delimited) break;
		}
	}

	/* Done talking to guest over LPD; close socket before Ghostscript runs so
	 * LaserWriter 8's Desktop PrintMonitor completes promptly without blocking. */
	sock.close_now();

	res.title = sanitize_job_title(ctrl_info.preferred_title());
	res.bytes = data_bytes;

	if (aborted || fail_status == "aborted") {
		cleanup_staging();
		res.is_job = false;
		res.status = "aborted";
		return res;
	}

	if (!fail_status.empty()) {
		cleanup_staging();
		res.format = "ps";
		res.status = fail_status;
		res.out_path = "";
		res.log_line = format_job_log(res.job_id, res.bytes, res.title, "", "ps", res.status);
		emit_log(res);
		return res;
	}

	if (!got_data || data_bytes == 0 || tmp_ps_path.empty() || staging_dir.empty()) {
		cleanup_staging();
		res.format = "ps";
		res.status = "truncated";
		res.out_path = "";
		res.log_line = format_job_log(res.job_id, res.bytes, res.title, "", "ps", res.status);
		emit_log(res);
		return res;
	}

	/* Convert spooled PostScript to PDF with Ghostscript (-P- -dSAFER) under a timeout. */
	const char *path_env = cfg.path_env_override.empty()
		? getenv("PATH")
		: cfg.path_env_override.c_str();
	const char *managed_gs = cfg.managed_gs_path.empty()
		? nullptr
		: cfg.managed_gs_path.c_str();
	const std::string gs_path = find_gs_in_path(path_env, managed_gs);

	const GsOutcome gs_out = run_ghostscript(gs_path, staging_dir,
	                                         cfg.gs_timeout_ms, cfg.max_pdf_bytes, stop_flag);
	const std::string tmp_pdf_path = staging_dir + "/out.pdf";

	if (gs_out == GsOutcome::aborted) {
		cleanup_staging();
		res.is_job = false;
		res.status = "aborted";
		return res;
	} else if (gs_out == GsOutcome::ok) {
		unlink(tmp_ps_path.c_str());
		tmp_ps_path.clear();
		const std::string published = publish_unique_file(tmp_pdf_path, cfg.output_dir,
		                                                  res.title, ".pdf", job_id);
		cleanup_staging();
		if (published.empty()) {
			res.format = "pdf";
			res.status = "publish-failed";
			res.out_path = "";
		} else {
			res.format = "pdf";
			res.status = "ok";
			res.out_path = published;
		}
	} else {
		unlink(tmp_pdf_path.c_str());
		const char *reason = (gs_out == GsOutcome::no_converter) ? "no-converter"
		                   : (gs_out == GsOutcome::timeout)      ? "converter-timeout"
		                   : (gs_out == GsOutcome::over_cap)     ? "pdf-over-cap"
		                   : "converter-failed";
		(void)chmod(tmp_ps_path.c_str(), 0644);
		const std::string published_ps = publish_unique_file(tmp_ps_path, cfg.output_dir,
		                                                     res.title, ".ps", job_id);
		if (!published_ps.empty()) tmp_ps_path.clear();
		cleanup_staging();
		res.format = "ps";
		res.status = reason;
		res.out_path = published_ps;
	}

	res.log_line = format_job_log(res.job_id, res.bytes, res.title,
	                              res.out_path, res.format.c_str(), res.status);
	emit_log(res);
	return res;
}

} // namespace

static bool is_launchd_minimal_path(const std::string &p)
{
	static constexpr const char kLaunchd[] = "/usr/bin:/bin:/usr/sbin:/sbin";
	if (p == kLaunchd) return true;
	/* Packaged SheepStation.app prepends `<App>/Contents/Resources/python/bin:` to
	 * launchd's minimal PATH at startup (python_runtime::install). Recognize that exact
	 * shape so Finder-launched release apps still discover Homebrew gs, while strict
	 * custom/test PATHs (e.g. `/usr/bin:/bin`) remain honored without fallback. */
	const size_t colon = p.find(':');
	if (colon == std::string::npos) return false;
	const std::string first = p.substr(0, colon);
	const std::string rest = p.substr(colon + 1);
	static constexpr const char kBundledSuffix[] = "/Contents/Resources/python/bin";
	const size_t suffix_len = sizeof(kBundledSuffix) - 1;
	return rest == kLaunchd && !first.empty() && first[0] == '/' &&
	       first.size() >= suffix_len &&
	       first.compare(first.size() - suffix_len, suffix_len, kBundledSuffix) == 0;
}

static bool verify_non_symlink_managed_gs(const char *managed_gs_path)
{
	if (!managed_gs_path || managed_gs_path[0] != '/') return false;
	std::string gs(managed_gs_path);
	/* Verify leaf gs (regular file), its parent bin/ dir, and grandparent ghostscript/ dir
	 * via lstat so a symlink at any of those three levels is refused (matching Rust). */
	struct stat st;
	if (lstat(gs.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || access(gs.c_str(), X_OK) != 0) {
		return false;
	}
	const size_t slash1 = gs.rfind('/');
	if (slash1 == std::string::npos || slash1 == 0) return false;
	const std::string bin_dir = gs.substr(0, slash1);
	if (lstat(bin_dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) return false;
	const size_t slash2 = bin_dir.rfind('/');
	if (slash2 == std::string::npos || slash2 == 0) return false;
	const std::string root_dir = bin_dir.substr(0, slash2);
	if (lstat(root_dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) return false;
	return true;
}

std::string default_managed_gs_path(const char *home_dir, const char *env_gs_dir)
{
	if (env_gs_dir && *env_gs_dir) {
		std::string raw(env_gs_dir);
		/* Reject control characters to stay aligned with Rust validation. */
		for (unsigned char c : raw) {
			if (c < 0x20 || c == 0x7f) return {};
		}
		size_t start = 0;
		while (start < raw.size() && raw[start] == ' ') ++start;
		size_t end = raw.size();
		while (end > start && raw[end - 1] == ' ') --end;
		std::string trimmed = raw.substr(start, end - start);
		if (!trimmed.empty()) {
			std::string lower = trimmed;
			for (char &c : lower) {
				if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
			}
			if (lower == "off" || lower == "0" || lower == "false" || lower == "none") {
				return {};
			}
			if (trimmed[0] != '/') return {};
			while (trimmed.size() > 1 && trimmed.back() == '/') trimmed.pop_back();
			return trimmed + "/bin/gs";
		}
	}
	if (!home_dir || !*home_dir || home_dir[0] != '/') return {};
	std::string h(home_dir);
	while (h.size() > 1 && h.back() == '/') h.pop_back();
#ifdef __APPLE__
	return h + "/Library/Application Support/SheepStation/tools/ghostscript/bin/gs";
#else
	return h + "/.local/share/SheepStation/tools/ghostscript/bin/gs";
#endif
}

std::string find_gs_in_path(const char *path_env, const char *managed_gs_path)
{
	auto check_dir = [](std::string dir) -> std::string {
		/* Reject relative PATH entries (e.g. "." or "") to prevent CWD hijacking. */
		if (dir.empty() || dir[0] != '/') return {};
		while (dir.size() > 1 && dir.back() == '/') dir.pop_back();
		std::string candidate = dir + "/gs";
		struct stat st;
		if (stat(candidate.c_str(), &st) == 0 && S_ISREG(st.st_mode) &&
		    access(candidate.c_str(), X_OK) == 0) {
			return candidate;
		}
		return {};
	};

	if (path_env && *path_env) {
		std::string p(path_env);
		size_t pos = 0;
		while (pos <= p.size()) {
			size_t colon = p.find(':', pos);
			std::string dir = (colon == std::string::npos) ? p.substr(pos) : p.substr(pos, colon - pos);
			std::string found = check_dir(dir);
			if (!found.empty()) return found;
			if (colon == std::string::npos) break;
			pos = colon + 1;
		}
		/* macOS Finder launches inherit launchd's minimal default PATH (with optional
		 * bundled Python bin prepended by SheepStation.app), which omits Homebrew.
		 * Only fall back to standard Homebrew locations for that exact shape; any custom
		 * PATH hiding gs (including tests) is honored strictly. */
		if (is_launchd_minimal_path(p)) {
			for (const char *extra : {"/opt/homebrew/bin", "/usr/local/bin"}) {
				std::string found = check_dir(extra);
				if (!found.empty()) return found;
			}
		}
	}

	/* On-demand SheepStation-managed PDF converter fallback (Issue #34): refuse symlinks. */
	if (verify_non_symlink_managed_gs(managed_gs_path)) {
		return std::string(managed_gs_path);
	}
	return {};
}

JobResult handle_lpd_connection(int fd, const LpdConfig &cfg, uint64_t job_id,
                                const std::function<void(const std::string &)> &log_fn)
{
	return handle_lpd_connection_impl(fd, cfg, job_id, nullptr, log_fn);
}

void runtime_start(const SwitchDecision &decision, const std::string &output_dir,
                   const std::string &managed_gs_path)
{
	RuntimeHolder &rt = runtime_state();
	std::shared_ptr<Generation> old_gen;
	{
		std::lock_guard<std::mutex> lk(rt.mu);
		old_gen = rt.gen;
		rt.cfg = LpdConfig{};
		rt.cfg.output_dir = output_dir;
		rt.cfg.managed_gs_path = managed_gs_path;
		rt.cfg.max_job_bytes = parse_env_u64_clamped("NS_PRINTER_MAX_JOB_BYTES",
		                                             rt.cfg.max_job_bytes, 1024ull, 1024ull * 1024ull * 1024ull);
		rt.cfg.idle_timeout_ms = parse_env_int_clamped("NS_PRINTER_IDLE_TIMEOUT_MS",
		                                               rt.cfg.idle_timeout_ms, 500, 300000);
		rt.cfg.gs_timeout_ms = parse_env_int_clamped("NS_PRINTER_GS_TIMEOUT_MS",
		                                             rt.cfg.gs_timeout_ms, 500, 300000);
		const bool ready = decision.on && !output_dir.empty() && output_dir[0] == '/';
		rt.enabled = ready;
		rt.gen = ready ? std::make_shared<Generation>() : nullptr;
	}
	if (old_gen) old_gen->stop_and_wake_all();
}

void runtime_start_from_prefs(const char *pref_printer, const char *env_printer,
                              const char *pref_dir, const char *env_dir,
                              const char *home_dir, bool network_on, const char *backend)
{
	const SwitchDecision d = decide_switch(
		pref_printer, env_printer, PRINTER_PRODUCT_DEFAULT_ON != 0, network_on, backend);
	const std::string dir = d.on ? output_dir_for(pref_dir, env_dir, home_dir) : std::string();
	const std::string managed_gs = d.on
		? default_managed_gs_path(home_dir, getenv("NS_PRINTER_GS_DIR"))
		: std::string();
	runtime_start(d, dir, managed_gs);
}

void runtime_restart()
{
	/* Stop and wake any stalled workers from the previous guest generation while
	 * keeping enabled state and config across a same-PID guest Restart. */
	RuntimeHolder &rt = runtime_state();
	std::shared_ptr<Generation> old_gen;
	{
		std::lock_guard<std::mutex> lk(rt.mu);
		old_gen = rt.gen;
		if (rt.enabled) {
			rt.gen = std::make_shared<Generation>();
		} else {
			rt.gen.reset();
		}
	}
	if (old_gen) {
		old_gen->stop_and_wake_all();
		rt.gs_cv.notify_all();
	}
}

void runtime_stop()
{
	RuntimeHolder &rt = runtime_state();
	std::shared_ptr<Generation> old_gen;
	{
		std::lock_guard<std::mutex> lk(rt.mu);
		rt.enabled = false;
		old_gen = std::move(rt.gen);
	}
	if (!old_gen) return;
	old_gen->stop_and_wake_all();
	rt.gs_cv.notify_all();
	/* Give active worker threads a brief moment to notice stopping and reap any child gs. */
	for (int i = 0; i < 100 && old_gen->active_conns.load(std::memory_order_acquire) > 0; ++i) {
		struct timespec ts{0, 20 * 1000 * 1000};
		nanosleep(&ts, nullptr);
	}
}

} // namespace printer

extern "C" int host_service_attach(uint32_t faddr, uint16_t fport, uint32_t special_addr,
                                   unsigned alias_lastbyte)
{
	printer::RuntimeHolder &rt = printer::runtime_state();
	std::shared_ptr<printer::Generation> gen;
	printer::LpdConfig cfg_copy;
	{
		std::lock_guard<std::mutex> lk(rt.mu);
		const int enabled = (rt.enabled && rt.gen && !rt.gen->stopping.load(std::memory_order_acquire)) ? 1 : 0;
		const int route = host_service_route_decide(enabled, faddr, fport, special_addr, alias_lastbyte);
		if (route != HOST_SERVICE_PRINTER) return -1;
		gen = rt.gen;
		if (gen->active_conns.load(std::memory_order_acquire) >= printer::kMaxActiveConns) {
			/* Enabled and matched, but at concurrency cap: refuse with ECONNREFUSED
			 * instead of letting slirp fall through to host 127.0.0.1:515. */
			return HOST_SERVICE_ATTACH_REFUSED;
		}
		gen->active_conns.fetch_add(1, std::memory_order_acq_rel);
		cfg_copy = rt.cfg;
	}

	int sv[2] = {-1, -1};
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
		gen->active_conns.fetch_sub(1, std::memory_order_acq_rel);
		return HOST_SERVICE_ATTACH_REFUSED;
	}
	printer::set_cloexec(sv[0]);
	printer::set_cloexec(sv[1]);
	printer::set_nonblock(sv[0]);
	printer::set_nonblock(sv[1]);
#ifdef SO_NOSIGPIPE
	int one = 1;
	setsockopt(sv[0], SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
	setsockopt(sv[1], SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
	int bufsize = 256 * 1024;
	setsockopt(sv[0], SOL_SOCKET, SO_SNDBUF, &bufsize, sizeof(bufsize));
	setsockopt(sv[0], SOL_SOCKET, SO_RCVBUF, &bufsize, sizeof(bufsize));
	setsockopt(sv[1], SOL_SOCKET, SO_SNDBUF, &bufsize, sizeof(bufsize));
	setsockopt(sv[1], SOL_SOCKET, SO_RCVBUF, &bufsize, sizeof(bufsize));

	const uint64_t job_id = rt.job_seq.fetch_add(1, std::memory_order_relaxed) + 1;
	const int worker_fd = sv[1];
	gen->register_fd(worker_fd);

	try {
		std::thread([worker_fd, cfg_copy, job_id, gen]() {
			struct Guard {
				std::shared_ptr<printer::Generation> g;
				~Guard() {
					g->active_conns.fetch_sub(1, std::memory_order_acq_rel);
				}
			} guard{gen};
			try {
				printer::handle_lpd_connection_impl(worker_fd, cfg_copy, job_id, gen.get(), nullptr);
			} catch (...) {
				/* ScopedFd inside handle_lpd_connection_impl unregisters and closes worker_fd. */
			}
		}).detach();
	} catch (...) {
		gen->unregister_fd(worker_fd);
		close(sv[0]);
		close(sv[1]);
		gen->active_conns.fetch_sub(1, std::memory_order_acq_rel);
		return HOST_SERVICE_ATTACH_REFUSED;
	}

	return sv[0];
}
