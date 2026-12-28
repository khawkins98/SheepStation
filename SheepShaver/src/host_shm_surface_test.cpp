/*
 * host_shm_surface_test.cpp - Unit tests for host_shm_surface and host_helper_supervisor.
 */
#include "host_helper_supervisor.h"
#include "host_shm_surface.h"

#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <set>
#include <spawn.h>
#include <string>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace {

#define CHECK(cond, msg)                                                         \
	do {                                                                         \
		if (!(cond)) {                                                           \
			std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg); \
			return 1;                                                            \
		}                                                                        \
	} while (0)

int test_shm_sizing_and_validate() {
	CHECK(sizeof(HostShmSurfaceHeader) == 64u, "HostShmSurfaceHeader must be 64 bytes");
	CHECK(ns_shm_round_page(0u) == 0u, "round_page(0)");
	CHECK(ns_shm_round_page(1u) == 16384u, "round_page(1)");
	CHECK(ns_shm_round_page(16384u) == 16384u, "round_page(16384)");
	CHECK(ns_shm_round_page(16385u) == 32768u, "round_page(16385)");
	CHECK(ns_shm_round_page(SIZE_MAX) == 0u, "round_page overflow rejected");

	CHECK(ns_shm_total_bytes(0u, 100u) == 0u, "zero width rejected");
	CHECK(ns_shm_total_bytes(100u, 0u) == 0u, "zero height rejected");
	CHECK(ns_shm_total_bytes(65536u, 65536u) == 0u, "huge dims overflow rejected");
	CHECK(ns_shm_total_bytes(0x80000000u, 0x80000000u) == 0u, "2^64 wrap dims rejected");
	CHECK(ns_shm_total_bytes(UINT32_MAX, UINT32_MAX) == 0u, "UINT32_MAX dims rejected");
	{
		int bad_fd = -1;
		void *bad_map = nullptr;
		size_t bad_sz = 0u;
		CHECK(!ns_shm_create_and_map("/sstst-ovf", 0x5453484Du, 0x80000000u, 0x80000000u,
		                             &bad_fd, &bad_map, &bad_sz),
		      "create_and_map rejects 2^64 wrap dims");
	}

	const uint32_t w = 64u, h = 48u;
	const uint32_t max_w = 1920u, max_h = 1080u;
	const uint32_t magic = 0x5453484Du;
	char name[64];
	std::snprintf(name, sizeof(name), "/sstst-%ld-1", static_cast<long>(::getpid()));

	int fd = -1;
	void *map = nullptr;
	size_t total = 0u;
	CHECK(ns_shm_create_and_map(name, magic, w, h, &fd, &map, &total), "create_and_map valid");
	CHECK(fd >= 0 && map != nullptr && total == ns_shm_total_bytes(w, h), "outputs valid");
	const int shm_fd_flags = ::fcntl(fd, F_GETFD, 0);
	CHECK(shm_fd_flags >= 0 && (shm_fd_flags & FD_CLOEXEC) != 0, "shm fd has FD_CLOEXEC");

	/* Name must already be unlinked. */
	errno = 0;
	int probe = ::shm_open(name, O_RDONLY, 0);
	CHECK(probe < 0 && errno == ENOENT, "shm name unlinked immediately");

	const auto *hdr = static_cast<const HostShmSurfaceHeader *>(map);
	CHECK(hdr->magic == magic, "hdr magic");
	CHECK(hdr->seq == 0u && hdr->active_idx == 0u, "hdr seq/active_idx zeroed");
	CHECK(hdr->width == w && hdr->height == h, "hdr dims");
	CHECK(hdr->rowbytes == w * 4u && hdr->buf_bytes == w * h * 4u, "hdr strides");

	const uint32_t claimed = static_cast<uint32_t>(total);
	CHECK(ns_shm_validate_fd(fd, w, h, max_w, max_h, claimed), "validate_fd valid");
	CHECK(!ns_shm_validate_fd(-1, w, h, max_w, max_h, claimed), "negative fd rejected");
	CHECK(!ns_shm_validate_fd(fd, max_w + 1u, h, max_w, max_h, claimed), "oversized width rejected");
	CHECK(!ns_shm_validate_fd(fd, w, max_h + 1u, max_w, max_h, claimed), "oversized height rejected");
	CHECK(!ns_shm_validate_fd(fd, w, h, max_w, max_h, claimed - 1u), "undersized claimed_size rejected");
	CHECK(!ns_shm_validate_fd(fd, w, h, max_w, max_h,
	                          static_cast<uint32_t>(ns_shm_total_bytes(max_w, max_h)) + 16384u),
	      "oversized claimed_size rejected");

	/* macOS shm_open() forbids resizing an existing object with a second ftruncate()
	 * and rounds backing sizes up to the 16 KiB page boundary, so open a fresh SHM
	 * object sized one full page short and confirm validate_fd rejects it. */
	char short_name[64];
	std::snprintf(short_name, sizeof(short_name), "/sstst-%ld-short", static_cast<long>(::getpid()));
	struct ShmUnlinkGuard {
		const char *name;
		bool active = true;
		~ShmUnlinkGuard() {
			if (active) ::shm_unlink(name);
		}
	} short_guard{short_name, true};
	int short_fd = ::shm_open(short_name, O_CREAT | O_EXCL | O_RDWR, 0600);
	CHECK(short_fd >= 0, "shm_open short");
	CHECK(total > 16384u && ::ftruncate(short_fd, static_cast<off_t>(total - 16384u)) == 0, "ftruncate short");
	::shm_unlink(short_name);
	short_guard.active = false;
	CHECK(!ns_shm_validate_fd(short_fd, w, h, max_w, max_h, claimed), "truncated fd rejected");
	::close(short_fd);

	::munmap(map, total);
	::close(fd);
	std::printf("[test] PASS: shm sizing, create_and_map, immediate unlink, validate_fd\n");
	return 0;
}

int test_shm_scatter() {
	/* Zero-dimension no-op. */
	CHECK(ns_shm_scatter_bgra_to_beargb(nullptr, 0u, 0u, 10u, 0u, nullptr, 0u) == HostShmScatterStatus::Ok,
	      "copy_w == 0 is no-op");
	CHECK(ns_shm_scatter_bgra_to_beargb(nullptr, 0u, 10u, 0u, 0u, nullptr, 0u) == HostShmScatterStatus::Ok,
	      "copy_h == 0 is no-op");

	/* Build a 17x5 BGRA32 LE pattern with distinct bytes per channel and pixel. */
	const uint32_t w = 17u, h = 5u;
	const uint32_t src_rowbytes = w * 4u + 12u; /* padded source stride */
	const uint32_t dst_rowbytes = w * 4u + 8u;  /* padded dest stride */
	std::vector<uint8_t> src(src_rowbytes * h, 0xCCu);
	std::vector<uint8_t> expected(dst_rowbytes * h, 0x5Au);
	for (uint32_t y = 0; y < h; ++y) {
		for (uint32_t x = 0; x < w; ++x) {
			const uint8_t b = static_cast<uint8_t>((x * 7u + y * 13u + 1u) & 0xFFu);
			const uint8_t g = static_cast<uint8_t>((x * 11u + y * 5u + 2u) & 0xFFu);
			const uint8_t r = static_cast<uint8_t>((x * 17u + y * 3u + 3u) & 0xFFu);
			const uint8_t a = static_cast<uint8_t>(0x80u + ((x + y) & 0x7Fu));
			uint8_t *sp = src.data() + y * src_rowbytes + x * 4u;
			sp[0] = b; sp[1] = g; sp[2] = r; sp[3] = a;
			uint8_t *ep = expected.data() + y * dst_rowbytes + x * 4u;
			ep[0] = a; ep[1] = r; ep[2] = g; ep[3] = b;
		}
	}

	/* 1. Contiguous aligned buffer (exercises NEON 4-pixel loop + tail pixel). */
	std::vector<uint8_t> dst1(dst_rowbytes * h, 0x5Au);
	HostGuestChunk full{dst1.data(), 0u, static_cast<uint32_t>(dst1.size())};
	CHECK(ns_shm_scatter_bgra_to_beargb(src.data(), src_rowbytes, w, h, dst_rowbytes, &full, 1u) ==
	      HostShmScatterStatus::Ok, "aligned scatter ok");
	CHECK(dst1 == expected, "aligned scatter bytes match BE ARGB32");

	/* 2. Mid-row and mid-pixel split chunks, out-of-order. */
	std::vector<uint8_t> dst2(dst_rowbytes * h, 0x5Au);
	const uint32_t s1 = dst_rowbytes * 1u + 13u; /* +1 byte into pixel */
	const uint32_t s2 = dst_rowbytes * 1u + 15u; /* +3 bytes into same pixel */
	const uint32_t s3 = dst_rowbytes * 3u + 6u;  /* +2 bytes into pixel */
	const uint32_t total = static_cast<uint32_t>(dst2.size());
	HostGuestChunk split[4] = {
		{dst2.data() + s2, s2, s3 - s2},
		{dst2.data(), 0u, s1},
		{dst2.data() + s3, s3, total - s3},
		{dst2.data() + s1, s1, s2 - s1},
	};
	CHECK(ns_shm_scatter_bgra_to_beargb(src.data(), src_rowbytes, w, h, dst_rowbytes, split, 4u) ==
	      HostShmScatterStatus::Ok, "split scatter ok");
	CHECK(dst2 == expected, "split mid-row/mid-pixel scatter bytes match BE ARGB32");

	/* 3. Gap rejection inside active row pixels. */
	std::vector<uint8_t> dst3(dst_rowbytes * h, 0x00u);
	HostGuestChunk gapped[2] = {
		{dst3.data(), 0u, 10u},
		{dst3.data() + 11u, 11u, total - 11u},
	};
	CHECK(ns_shm_scatter_bgra_to_beargb(src.data(), src_rowbytes, w, h, dst_rowbytes, gapped, 2u) ==
	      HostShmScatterStatus::ForbiddenMem, "gap rejected with ForbiddenMem");

	/* 4. Integer overflow and bad-arg rejections. */
	HostGuestChunk overflow_chunk{dst3.data(), UINT32_MAX - 3u, 8u};
	CHECK(ns_shm_scatter_bgra_to_beargb(src.data(), src_rowbytes, 1u, 1u, 4u, &overflow_chunk, 1u) ==
	      HostShmScatterStatus::ForbiddenMem, "offset+len overflow rejected");
	CHECK(ns_shm_scatter_bgra_to_beargb(src.data(), 4u, 2u, 2u, 0x80000001u, &full, 1u) ==
	      HostShmScatterStatus::BadArg, "src_rowbytes < copy_w*4 rejected");
	CHECK(ns_shm_scatter_bgra_to_beargb(src.data(), 0x40000000u * 4u, 0x40000001u, 1u, 4u, &full, 1u) ==
	      HostShmScatterStatus::BadArg, "copy_w*4 uint32 overflow rejected");
	CHECK(ns_shm_scatter_bgra_to_beargb(src.data(), 4u, 1u, 0x40000000u, 8u, &full, 1u) ==
	      HostShmScatterStatus::ForbiddenMem, "last_row_end > UINT32_MAX rejected");
	CHECK(ns_shm_scatter_bgra_to_beargb(nullptr, src_rowbytes, w, h, dst_rowbytes, &full, 1u) ==
	      HostShmScatterStatus::BadArg, "null src rejected");
	CHECK(ns_shm_scatter_bgra_to_beargb(src.data(), src_rowbytes, w, h, dst_rowbytes, &full, 65537u) ==
	      HostShmScatterStatus::BadArg, "excessive chunk count rejected");

	std::printf("[test] PASS: shm scatter NEON/scalar, mid-pixel splits, gaps, overflow\n");
	return 0;
}

int test_shm_scatter_rgba() {
	/* Zero-dimension no-op. */
	CHECK(ns_shm_scatter_rgba_to_beargb(nullptr, 0u, 0u, 10u, 0u, nullptr, 0u) == HostShmScatterStatus::Ok,
	      "rgba copy_w == 0 is no-op");
	CHECK(ns_shm_scatter_rgba_to_beargb(nullptr, 0u, 10u, 0u, 0u, nullptr, 0u) == HostShmScatterStatus::Ok,
	      "rgba copy_h == 0 is no-op");

	/* Build a 17x5 RGBA8 pattern with distinct bytes per channel and pixel. */
	const uint32_t w = 17u, h = 5u;
	const uint32_t src_rowbytes = w * 4u + 12u;
	const uint32_t dst_rowbytes = w * 4u + 8u;
	std::vector<uint8_t> src(src_rowbytes * h, 0xCCu);
	std::vector<uint8_t> expected(dst_rowbytes * h, 0x5Au);
	for (uint32_t y = 0; y < h; ++y) {
		for (uint32_t x = 0; x < w; ++x) {
			const uint8_t r = static_cast<uint8_t>((x * 17u + y * 3u + 1u) & 0xFFu);
			const uint8_t g = static_cast<uint8_t>((x * 11u + y * 5u + 2u) & 0xFFu);
			const uint8_t b = static_cast<uint8_t>((x * 7u + y * 13u + 3u) & 0xFFu);
			const uint8_t a = static_cast<uint8_t>(0x80u + ((x + y) & 0x7Fu));
			uint8_t *sp = src.data() + y * src_rowbytes + x * 4u;
			sp[0] = r; sp[1] = g; sp[2] = b; sp[3] = a;
			uint8_t *ep = expected.data() + y * dst_rowbytes + x * 4u;
			ep[0] = a; ep[1] = r; ep[2] = g; ep[3] = b;
		}
	}

	/* 1. Contiguous aligned buffer (exercises NEON vqtbl1q_u8 4-pixel loop + scalar tail). */
	std::vector<uint8_t> dst1(dst_rowbytes * h, 0x5Au);
	HostGuestChunk full{dst1.data(), 0u, static_cast<uint32_t>(dst1.size())};
	CHECK(ns_shm_scatter_rgba_to_beargb(src.data(), src_rowbytes, w, h, dst_rowbytes, &full, 1u) ==
	      HostShmScatterStatus::Ok, "rgba aligned scatter ok");
	CHECK(dst1 == expected, "rgba aligned scatter bytes match BE ARGB32");

	/* 2. Mid-row and mid-pixel split chunks, out-of-order. */
	std::vector<uint8_t> dst2(dst_rowbytes * h, 0x5Au);
	const uint32_t s1 = dst_rowbytes * 1u + 13u; /* +1 byte into pixel */
	const uint32_t s2 = dst_rowbytes * 1u + 15u; /* +3 bytes into same pixel */
	const uint32_t s3 = dst_rowbytes * 3u + 6u;  /* +2 bytes into pixel */
	const uint32_t total = static_cast<uint32_t>(dst2.size());
	HostGuestChunk split[4] = {
		{dst2.data() + s2, s2, s3 - s2},
		{dst2.data(), 0u, s1},
		{dst2.data() + s3, s3, total - s3},
		{dst2.data() + s1, s1, s2 - s1},
	};
	CHECK(ns_shm_scatter_rgba_to_beargb(src.data(), src_rowbytes, w, h, dst_rowbytes, split, 4u) ==
	      HostShmScatterStatus::Ok, "rgba split scatter ok");
	CHECK(dst2 == expected, "rgba split mid-row/mid-pixel scatter bytes match BE ARGB32");

	/* 3. Gap rejection inside active row pixels. */
	std::vector<uint8_t> dst3(dst_rowbytes * h, 0x00u);
	HostGuestChunk gapped[2] = {
		{dst3.data(), 0u, 10u},
		{dst3.data() + 11u, 11u, total - 11u},
	};
	CHECK(ns_shm_scatter_rgba_to_beargb(src.data(), src_rowbytes, w, h, dst_rowbytes, gapped, 2u) ==
	      HostShmScatterStatus::ForbiddenMem, "rgba gap rejected with ForbiddenMem");

	/* 4. Integer overflow and bad-arg rejections. */
	HostGuestChunk overflow_chunk{dst3.data(), UINT32_MAX - 3u, 8u};
	CHECK(ns_shm_scatter_rgba_to_beargb(src.data(), src_rowbytes, 1u, 1u, 4u, &overflow_chunk, 1u) ==
	      HostShmScatterStatus::ForbiddenMem, "rgba offset+len overflow rejected");
	CHECK(ns_shm_scatter_rgba_to_beargb(src.data(), 4u, 2u, 2u, 0x80000001u, &full, 1u) ==
	      HostShmScatterStatus::BadArg, "rgba src_rowbytes < copy_w*4 rejected");
	CHECK(ns_shm_scatter_rgba_to_beargb(src.data(), 0x40000000u * 4u, 0x40000001u, 1u, 4u, &full, 1u) ==
	      HostShmScatterStatus::BadArg, "rgba copy_w*4 uint32 overflow rejected");
	CHECK(ns_shm_scatter_rgba_to_beargb(src.data(), 4u, 1u, 0x40000000u, 8u, &full, 1u) ==
	      HostShmScatterStatus::ForbiddenMem, "rgba last_row_end > UINT32_MAX rejected");
	CHECK(ns_shm_scatter_rgba_to_beargb(nullptr, src_rowbytes, w, h, dst_rowbytes, &full, 1u) ==
	      HostShmScatterStatus::BadArg, "rgba null src rejected");
	CHECK(ns_shm_scatter_rgba_to_beargb(src.data(), src_rowbytes, w, h, dst_rowbytes, &full, 65537u) ==
	      HostShmScatterStatus::BadArg, "rgba excessive chunk count rejected");

	std::printf("[test] PASS: shm scatter RGBA NEON/scalar, mid-pixel splits, gaps, overflow\n");
	return 0;
}

int test_wait_pid_reap_bounded() {
	/* 1. Normal exit child. */
	pid_t p1 = ::fork();
	CHECK(p1 >= 0, "fork p1");
	if (p1 == 0) _exit(0);
	CHECK(ns_host_wait_pid_reap_bounded(p1, 1000, false), "reap normal exit");
	int st = 0;
	errno = 0;
	CHECK(::waitpid(p1, &st, WNOHANG) < 0 && errno == ECHILD, "no zombie left for p1");

	/* 2. Sleeping child force-killed after short timeout. */
	pid_t p2 = ::fork();
	CHECK(p2 >= 0, "fork p2");
	if (p2 == 0) {
		::sleep(30);
		_exit(0);
	}
	CHECK(ns_host_wait_pid_reap_bounded(p2, 20, false), "timeout SIGKILL reap");
	errno = 0;
	CHECK(::waitpid(p2, &st, WNOHANG) < 0 && errno == ECHILD, "no zombie left for p2");

	/* 3. Immediate kill_now reap. */
	pid_t p3 = ::fork();
	CHECK(p3 >= 0, "fork p3");
	if (p3 == 0) {
		::sleep(30);
		_exit(0);
	}
	CHECK(ns_host_wait_pid_reap_bounded(p3, 100, true), "kill_now reap");
	errno = 0;
	CHECK(::waitpid(p3, &st, WNOHANG) < 0 && errno == ECHILD, "no zombie left for p3");

	std::printf("[test] PASS: ns_host_wait_pid_reap_bounded (normal, timeout SIGKILL, kill_now)\n");
	return 0;
}

std::set<std::string> list_tmp_sshlp_dirs() {
	std::set<std::string> out;
	DIR *dir = ::opendir("/tmp");
	if (!dir) return out;
	while (struct dirent *ent = ::readdir(dir)) {
		if (std::strncmp(ent->d_name, "sshlp-", 6) == 0) {
			out.insert(ent->d_name);
		}
	}
	::closedir(dir);
	return out;
}

struct EnvVarGuard {
	std::string name;
	bool had = false;
	std::string prev;
	explicit EnvVarGuard(const char *n) : name(n) {
		const char *v = std::getenv(n);
		if (v) {
			had = true;
			prev = v;
		}
	}
	~EnvVarGuard() {
		if (had) ::setenv(name.c_str(), prev.c_str(), 1);
		else ::unsetenv(name.c_str());
	}
};

struct SigMaskGuard {
	bool active = false;
	sigset_t saved;
	SigMaskGuard() {
		if (::pthread_sigmask(SIG_SETMASK, nullptr, &saved) == 0) {
			active = true;
		}
	}
	~SigMaskGuard() {
		if (active) {
			(void)::pthread_sigmask(SIG_SETMASK, &saved, nullptr);
		}
	}
};

int test_helper_spawn_isolation_and_cleanup() {
	const std::set<std::string> baseline_dirs = list_tmp_sshlp_dirs();

	char tmpdir[] = "/tmp/sstst-hlp-XXXXXX";
	CHECK(::mkdtemp(tmpdir) != nullptr, "mkdtemp for helper script");
	const std::string script_path = std::string(tmpdir) + "/helper.sh";
	const std::string report_path = std::string(tmpdir) + "/report.txt";
	struct CleanupTmp {
		std::string script;
		std::string report;
		std::string dir;
		int fd_r = -1;
		int fd_w = -1;
		int leak_fd = -1;
		~CleanupTmp() {
			if (fd_r >= 0) ::close(fd_r);
			if (fd_w >= 0) ::close(fd_w);
			if (leak_fd >= 0) ::close(leak_fd);
			::unlink(script.c_str());
			::unlink(report.c_str());
			::rmdir(dir.c_str());
		}
	} cleanup{script_path, report_path, tmpdir, -1, -1, -1};

	int pfd[2] = {-1, -1};
	CHECK(::pipe(pfd) == 0, "pipe for FD leak check");
	cleanup.fd_r = pfd[0];
	cleanup.fd_w = pfd[1];
	/* Dup onto a high FD (>= 40) without FD_CLOEXEC so sh/python startup cannot reuse its number. */
	const int leak_fd = ::fcntl(pfd[1], F_DUPFD, 40);
	CHECK(leak_fd >= 40, "fcntl F_DUPFD leak_fd");
	cleanup.leak_fd = leak_fd;
	const int fd_flags = ::fcntl(leak_fd, F_GETFD, 0);
	CHECK(fd_flags >= 0 && (fd_flags & FD_CLOEXEC) == 0, "leak_fd must NOT have FD_CLOEXEC");

	FILE *fp = std::fopen(script_path.c_str(), "w");
	CHECK(fp != nullptr, "fopen helper script");
	const char *script_body =
	    "#!/bin/sh\n"
	    "exec /usr/bin/python3 - \"$@\" <<'PY'\n"
	    "import errno, os, signal, socket, stat, sys\n"
	    "sock_path = sys.argv[sys.argv.index('--sock') + 1]\n"
	    "report_path = os.environ['SS_TEST_REPORT']\n"
	    "errors = []\n"
	    "for k in ('NS_GUEST_AGENT_NONCE', 'NS_TESTBENCH_TOKEN', 'NS_MCP_SECRET'):\n"
	    "    if k in os.environ:\n"
	    "        errors.append('leaked_env:' + k)\n"
	    "mode = stat.S_IMODE(os.stat(os.path.dirname(sock_path)).st_mode)\n"
	    "if mode != 0o700:\n"
	    "    errors.append('bad_dir_mode:' + oct(mode))\n"
	    "if os.environ.get('SS_CHECK_SIGMASK') == '1':\n"
	    "    if signal.SIGTERM in signal.pthread_sigmask(signal.SIG_BLOCK, set()):\n"
	    "        errors.append('sigterm_blocked')\n"
	    "if os.environ.get('SS_CHECK_CLOEXEC') == '1':\n"
	    "    lfd = int(os.environ['SS_TEST_LEAK_FD'])\n"
	    "    try:\n"
	    "        os.fstat(lfd)\n"
	    "        errors.append('leaked_fd:' + str(lfd))\n"
	    "    except OSError as e:\n"
	    "        if e.errno != errno.EBADF:\n"
	    "            errors.append('unexpected_fd_err:' + str(e.errno))\n"
	    "with open(report_path, 'w') as rf:\n"
	    "    rf.write('OK' if not errors else ','.join(errors))\n"
	    "s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)\n"
	    "s.connect(sock_path)\n"
	    "s.recv(1)\n"
	    "s.close()\n"
	    "PY\n";
	CHECK(std::fputs(script_body, fp) != EOF, "write helper script");
	CHECK(std::fclose(fp) == 0, "fclose helper script");
	CHECK(::chmod(script_path.c_str(), 0700) == 0, "chmod helper script");

	EnvVarGuard g1("NS_GUEST_AGENT_NONCE");
	EnvVarGuard g2("NS_TESTBENCH_TOKEN");
	EnvVarGuard g3("NS_MCP_SECRET");
	::setenv("NS_GUEST_AGENT_NONCE", "secret-ga", 1);
	::setenv("NS_TESTBENCH_TOKEN", "secret-tb", 1);
	::setenv("NS_MCP_SECRET", "secret-mcp", 1);

	{
		/* Simulate ns_term_route.h blocking SIGTERM process-wide and verify the
		 * spawned helper starts with SIGTERM unblocked; restore via RAII. */
		SigMaskGuard sig_guard;
		CHECK(sig_guard.active, "save parent signal mask");
		sigset_t block_term;
		sigemptyset(&block_term);
		sigaddset(&block_term, SIGTERM);
		CHECK(::pthread_sigmask(SIG_BLOCK, &block_term, nullptr) == 0, "block SIGTERM in parent");

		HostUnixHelperConfig cfg;
		cfg.helper_bin = script_path;
		cfg.connect_timeout_ms = 5000;
		cfg.env_overrides.emplace_back("SS_TEST_REPORT", report_path);
		cfg.env_overrides.emplace_back("SS_TEST_LEAK_FD", std::to_string(leak_fd));
#if defined(POSIX_SPAWN_SETSIGMASK)
		cfg.env_overrides.emplace_back("SS_CHECK_SIGMASK", "1");
#else
		cfg.env_overrides.emplace_back("SS_CHECK_SIGMASK", "0");
#endif
#if defined(POSIX_SPAWN_CLOEXEC_DEFAULT)
		cfg.env_overrides.emplace_back("SS_CHECK_CLOEXEC", "1");
#else
		cfg.env_overrides.emplace_back("SS_CHECK_CLOEXEC", "0");
#endif

		HostUnixHelperSession session;
		CHECK(session.ensure_running(cfg, nullptr), "helper script ensure_running");
		CHECK(list_tmp_sshlp_dirs() == baseline_dirs, "mkdtemp socket dir cleaned up after connect");
		uint32_t rsp_type = 0u, rsp_len = 0u;
		uint8_t rsp_buf[16] = {};
		CHECK(!session.send_req_recv_rsp(1u, nullptr, 4u, rsp_type, rsp_buf, sizeof(rsp_buf), rsp_len, nullptr),
		      "send_req_recv_rsp rejects null req with nonzero len");
		CHECK(!session.send_req_recv_rsp(1u, nullptr, 0u, rsp_type, nullptr, sizeof(rsp_buf), rsp_len, nullptr),
		      "send_req_recv_rsp rejects null rsp_buf with nonzero cap");
		session.shutdown(false);
	}

	FILE *rfp = std::fopen(report_path.c_str(), "r");
	CHECK(rfp != nullptr, "fopen report");
	char rbuf[256] = {};
	const size_t rn = std::fread(rbuf, 1, sizeof(rbuf) - 1, rfp);
	std::fclose(rfp);
	rbuf[rn] = '\0';
	if (std::strcmp(rbuf, "OK") != 0) {
		std::fprintf(stderr, "FAIL: helper isolation report=%s\n", rbuf);
		return 1;
	}

	/* Early-exit helper path: must return false without leaking /tmp/sshlp-* or signaling a reaped PID. */
	{
		HostUnixHelperConfig fail_cfg;
		fail_cfg.helper_bin = "/usr/bin/true";
		fail_cfg.connect_timeout_ms = 1000;
		HostUnixHelperSession fail_session;
		CHECK(!fail_session.ensure_running(fail_cfg, nullptr), "early-exit helper fails cleanly");
		CHECK(list_tmp_sshlp_dirs() == baseline_dirs, "mkdtemp socket dir cleaned up after early exit");
	}

	std::printf("[test] PASS: helper spawn FD isolation, env scrubbing, SIGTERM unmask, 0700 mkdtemp cleanup\n");
	return 0;
}

} // namespace

int main() {
	if (test_shm_sizing_and_validate() != 0) return 1;
	if (test_shm_scatter() != 0) return 1;
	if (test_shm_scatter_rgba() != 0) return 1;
	if (test_wait_pid_reap_bounded() != 0) return 1;
	if (test_helper_spawn_isolation_and_cleanup() != 0) return 1;
	std::printf("[test] ALL HOST SHM & SUPERVISOR CHECKS PASSED\n");
	return 0;
}
