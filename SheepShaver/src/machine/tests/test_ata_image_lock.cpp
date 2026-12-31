/*
 *  test_ata_image_lock.cpp - one writer per ATA disk image.
 *
 *  Two emulators writing one HFS+ image corrupt it, so AtaBackendOpenFile takes an exclusive
 *  flock(2) on a writable image. This file proves the refusal and, as important, every case that
 *  must keep working: readers, volumes without locks, reopening after close, and a disk that is
 *  free again once the emulator has gone, even if a helper it started is still running.
 *
 *  The file defines flock() itself. The linker binds dev_ata.cpp's call to this definition, which
 *  forwards to the C library unless a case asks for a failure. That imitates a volume without
 *  locks with no test hook in the product code. It does NOT prove what any real network volume
 *  returns.
 */
#include "dev_ata.h"
#include <assert.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

// Not <sys/file.h>: its flock() declaration differs between platforms (glibc adds a throw spec).
#ifndef LOCK_EX
#define LOCK_SH 1
#define LOCK_EX 2
#define LOCK_NB 4
#endif

static int n_pass = 0;
#define CHECK(cond) do { \
	if (!(cond)) { fprintf(stdout, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); exit(1); } \
	n_pass++; } while (0)

static int g_flock_errno = 0;       // nonzero: every flock() fails with this
static int g_flock_eintr_left = 0;  // fail this many calls with EINTR first
extern "C" int flock(int fd, int op)
{
	typedef int (*flock_fn)(int, int);
	static flock_fn real = (flock_fn)dlsym(RTLD_NEXT, "flock");
	assert(real != NULL);
	if (g_flock_eintr_left > 0) { g_flock_eintr_left--; errno = EINTR; return -1; }
	if (g_flock_errno) { errno = g_flock_errno; return -1; }
	return real(fd, op);
}

struct Image {
	char path[64];
	explicit Image(off_t bytes = 8 * ATA_SECTOR_SIZE)
	{
		strcpy(path, "/tmp/test_ata_image_lock.XXXXXX");
		const int fd = mkstemp(path);
		CHECK(fd >= 0);
		CHECK(ftruncate(fd, bytes) == 0);
		close(fd);
	}
	~Image() { unlink(path); }
};

// Run one open with stderr captured, so the message a user sees is part of the test.
static int open_logged(const char *path, AtaBackend *be, std::string *log)
{
	FILE *tmp = tmpfile();
	CHECK(tmp != NULL);
	fflush(stderr);
	const int saved = dup(STDERR_FILENO);
	dup2(fileno(tmp), STDERR_FILENO);
	const int rc = AtaBackendOpenFile(path, be);
	fflush(stderr);
	dup2(saved, STDERR_FILENO);
	close(saved);
	log->clear();
	rewind(tmp);
	char buf[512];
	size_t n;
	while ((n = fread(buf, 1, sizeof(buf), tmp)) > 0) log->append(buf, n);
	fclose(tmp);
	return rc;
}

static int lines(const std::string &s)
{
	int n = 0;
	for (char c : s) n += c == '\n';
	return n;
}

static bool write_and_read_back(const AtaBackend *be, uint8_t value)
{
	uint8_t out[ATA_SECTOR_SIZE], in[ATA_SECTOR_SIZE] = {};
	memset(out, value, sizeof(out));
	return be->write_sector && be->write_sector(be->opaque, 3, out) == 0 &&
	       be->read_sector(be->opaque, 3, in) == 0 && memcmp(out, in, sizeof(in)) == 0;
}

// True if a separate process could open the image as a second writer.
static bool other_process_can_write(const char *path)
{
	fflush(NULL);
	const pid_t pid = fork();
	CHECK(pid >= 0);
	if (pid == 0) {
		AtaBackend be;
		freopen("/dev/null", "w", stderr);
		_exit(AtaBackendOpenFile(path, &be) == 0 ? 0 : 1);
	}
	int status = 0;
	CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status));
	return WEXITSTATUS(status) == 0;
}

static void test_second_writer_is_refused()
{
	Image img;
	AtaBackend first, second;
	std::string log;
	CHECK(open_logged(img.path, &first, &log) == 0);
	CHECK(log.empty());                       // the ordinary case adds no output
	CHECK(open_logged(img.path, &second, &log) == ATA_BACKEND_IN_USE);
	CHECK(lines(log) == 1);
	CHECK(log.find(img.path) != std::string::npos);
	CHECK(log.find("already has it open") != std::string::npos);
	CHECK(log.find("Shut down the other Mac") != std::string::npos);
	CHECK(!other_process_can_write(img.path));
	CHECK(write_and_read_back(&first, 0xA5)); // the first Mac is not disturbed
	AtaBackendCloseFile(&first);
	CHECK(other_process_can_write(img.path));
	CHECK(open_logged(img.path, &second, &log) == 0);
	CHECK(write_and_read_back(&second, 0x5A));
	AtaBackendCloseFile(&second);
}

static void test_readers_are_not_affected()
{
	if (geteuid() == 0) {
		// Root can write a 0444 file, so the read-only fallback cannot be reached this way.
		printf("test_ata_image_lock: readers UNMEASURED (running as root)\n");
		return;
	}
	Image img;
	AtaBackend writer, a, b;
	std::string log;
	CHECK(AtaBackendOpenFile(img.path, &writer) == 0);
	CHECK(chmod(img.path, 0444) == 0);
	CHECK(open_logged(img.path, &a, &log) == 0 && a.read_only && !a.write_sector);
	CHECK(log.empty());
	CHECK(AtaBackendOpenFile(img.path, &b) == 0 && b.read_only);   // beside a writer and a reader
	AtaBackendCloseFile(&writer);
	uint8_t sector[ATA_SECTOR_SIZE];
	CHECK(a.read_sector(a.opaque, 0, sector) == 0 && b.read_sector(b.opaque, 0, sector) == 0);
	CHECK(chmod(img.path, 0644) == 0);
	CHECK(AtaBackendOpenFile(img.path, &writer) == 0);             // readers hold no lock
	AtaBackendCloseFile(&writer);
	AtaBackendCloseFile(&a);
	AtaBackendCloseFile(&b);
}

static void test_volume_without_locks_works_as_before()
{
	for (int err : { ENOTSUP, EOPNOTSUPP, ENOLCK, EINVAL }) {
		Image img;
		AtaBackend first, second;
		std::string log;
		g_flock_errno = err;
		const int rc = open_logged(img.path, &first, &log);
		CHECK(rc == 0 && !first.read_only);
		CHECK(lines(log) == 1);
		CHECK(log.find(img.path) != std::string::npos);
		CHECK(write_and_read_back(&first, 0x3C));
		CHECK(open_logged(img.path, &second, &log) == 0);          // unprotected, as today
		g_flock_errno = 0;
		AtaBackendCloseFile(&first);
		AtaBackendCloseFile(&second);
	}
}

static void test_interrupted_lock_is_retried()
{
	Image img;
	AtaBackend first;
	std::string log;
	g_flock_eintr_left = 3;
	CHECK(open_logged(img.path, &first, &log) == 0 && log.empty());
	CHECK(g_flock_eintr_left == 0);
	CHECK(!other_process_can_write(img.path));
	AtaBackendCloseFile(&first);
}

static void test_rejected_image_leaves_no_lock()
{
	Image img(ATA_SECTOR_SIZE + 1);           // not whole sectors: refused after the lock is taken
	AtaBackend be;
	CHECK(AtaBackendOpenFile(img.path, &be) == -1);
	CHECK(truncate(img.path, 8 * ATA_SECTOR_SIZE) == 0);
	CHECK(AtaBackendOpenFile(img.path, &be) == 0);
	AtaBackendCloseFile(&be);
}

// Start a helper the way the engine's fork()+exec sites do (serial, network script, slirp): no
// descriptor clean-up in the child. The helper outlives this call.
static pid_t start_helper()
{
	int ready[2];
	CHECK(pipe(ready) == 0);
	CHECK(fcntl(ready[1], F_SETFD, FD_CLOEXEC) == 0);
	const pid_t pid = fork();
	CHECK(pid >= 0);
	if (pid == 0) {
		close(ready[0]);
		execl("/bin/sleep", "sleep", "60", (char *)NULL);
		_exit(127);
	}
	close(ready[1]);
	char c;
	CHECK(read(ready[0], &c, 1) == 0);        // EOF: exec has happened
	close(ready[0]);
	return pid;
}

static void stop_helper(pid_t pid)
{
	CHECK(kill(pid, 0) == 0);                 // still running, so the case really tested it
	kill(pid, SIGKILL);
}

static void test_helper_does_not_keep_a_closed_disk_locked()
{
	Image img;
	AtaBackend first, second;
	CHECK(AtaBackendOpenFile(img.path, &first) == 0);
	const pid_t helper = start_helper();
	AtaBackendCloseFile(&first);
	const int rc = AtaBackendOpenFile(img.path, &second);
	stop_helper(helper);
	waitpid(helper, NULL, 0);
	CHECK(rc == 0);
	AtaBackendCloseFile(&second);
}

static void test_killed_emulator_frees_the_disk_while_its_helper_lives()
{
	Image img;
	int link[2];
	CHECK(pipe(link) == 0);
	fflush(NULL);
	const pid_t emulator = fork();
	CHECK(emulator >= 0);
	if (emulator == 0) {
		AtaBackend be;
		pid_t helper = -1;
		if (AtaBackendOpenFile(img.path, &be) == 0) helper = start_helper();
		if (write(link[1], &helper, sizeof(helper)) != (ssize_t)sizeof(helper)) _exit(1);
		for (;;) pause();
	}
	pid_t helper = -1;
	CHECK(read(link[0], &helper, sizeof(helper)) == (ssize_t)sizeof(helper) && helper > 0);
	const bool refused_while_running = !other_process_can_write(img.path);
	CHECK(kill(emulator, SIGKILL) == 0);
	CHECK(waitpid(emulator, NULL, 0) == emulator);
	const bool free_afterwards = other_process_can_write(img.path);
	stop_helper(helper);
	close(link[0]);
	close(link[1]);
	CHECK(refused_while_running);
	CHECK(free_afterwards);
}

#ifdef O_EXLOCK
// The classic .Disk path (Sys_open) and hdiutil lock with O_EXLOCK/O_SHLOCK. The two kinds of
// open must see each other.
static void test_agrees_with_o_exlock()
{
	Image img;
	AtaBackend be;
	std::string log;
	CHECK(AtaBackendOpenFile(img.path, &be) == 0);
	CHECK(open(img.path, O_RDWR | O_EXLOCK | O_NONBLOCK) < 0 && errno == EAGAIN);
	AtaBackendCloseFile(&be);
	for (int mode : { O_RDWR | O_EXLOCK, O_RDONLY | O_SHLOCK }) {
		const int fd = open(img.path, mode | O_NONBLOCK);
		CHECK(fd >= 0);
		CHECK(open_logged(img.path, &be, &log) == ATA_BACKEND_IN_USE);
		close(fd);
		CHECK(AtaBackendOpenFile(img.path, &be) == 0);
		AtaBackendCloseFile(&be);
	}
}
#endif

static const struct { const char *name; void (*run)(); } kCases[] = {
	{ "second-writer", test_second_writer_is_refused },
	{ "readers", test_readers_are_not_affected },
	{ "no-lock-volume", test_volume_without_locks_works_as_before },
	{ "interrupted", test_interrupted_lock_is_retried },
	{ "rejected-image", test_rejected_image_leaves_no_lock },
	{ "helper-after-close", test_helper_does_not_keep_a_closed_disk_locked },
	{ "helper-after-kill", test_killed_emulator_frees_the_disk_while_its_helper_lives },
#ifdef O_EXLOCK
	{ "o-exlock", test_agrees_with_o_exlock },
#endif
};

int main(int argc, char **argv)
{
	for (const auto &c : kCases) {
		if (argc > 1 && strcmp(argv[1], c.name) != 0) continue;
		c.run();
		printf("test_ata_image_lock: %s ok\n", c.name);
	}
	CHECK(n_pass > 0);
	printf("test_ata_image_lock: RESULT: ALL PASS (%d checks)\n", n_pass);
	return 0;
}
