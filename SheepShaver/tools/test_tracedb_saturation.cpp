/* Direct drain regression: synthetic host records only, no guest execution.
 * Build from SheepShaver/: c++ -std=c++11 -Isrc/kpx_cpu/src
 * tools/test_tracedb_saturation.cpp -o /private/test-owner/tracedb-saturation
 * Run with a private temporary directory as the sole argument. */
#include <cassert>
#include <cerrno>
#include <string>
#include "cpu/jit/aarch64/arena_tracedb.h"

uint32_t RAMBase = 0;

static std::string read_file(const std::string &path)
{
	FILE *fp = fopen(path.c_str(), "rb");
	assert(fp);
	std::string text;
	char buf[1024];
	size_t n;
	while ((n = fread(buf, 1, sizeof(buf), fp))) text.append(buf, n);
	assert(!ferror(fp));
	fclose(fp);
	return text;
}

static void check_case(const std::string &dir, bool crash, unsigned head,
                       bool reset, unsigned after_reset)
{
	const std::string stem = dir + "/" + (crash ? "crash" : "normal") +
	    "-" + std::to_string(head) + (reset ? "-reset-" + std::to_string(after_reset) : "");
	const std::string path = stem + ".trace", errors = stem + ".stderr";
	uint32_t records[3 * ARENA_STLOG_STRIDE_WORDS] = {};
	for (unsigned i = 0; i < 3; ++i) {
		records[i * ARENA_STLOG_STRIDE_WORDS] = 0x50000000 + 4 * i;
		records[i * ARENA_STLOG_STRIDE_WORDS + 1] = 0xf20 + 4 * i;
		records[i * ARENA_STLOG_STRIDE_WORDS + 2] = 0x12345678 + i;
		records[i * ARENA_STLOG_STRIDE_WORDS + 3] = 0x68000100;
		records[i * ARENA_STLOG_STRIDE_WORDS + 4] = 4;
	}
	g_arena_ring = records;
	g_arena_cap = 3;
	g_arena_head = head;
	s_arena_overflow = 0; // Authentic emitter never increments this field.
	s_arena_state = 1;
	s_arena_drained = 0;
	s_arena_generation = 7;
	assert(setenv("NS_M18_TRACEDB_JIT", path.c_str(), 1) == 0);
	s_arena_crash_fd = open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
	assert(s_arena_crash_fd >= 0);
	if (reset) {
		assert(ppc_jit_tracedb_reset_window());
		assert(g_arena_head == 0 && s_arena_overflow == 0 && s_arena_generation == 8);
		g_arena_head = after_reset;
		head = after_reset;
	}
	uint64_t observed_head, capacity, overflow, generation;
	assert(ppc_jit_tracedb_status(&observed_head, &capacity, &overflow, &generation));
	assert(observed_head == head && capacity == 3 && overflow == 0);
	assert(generation == (reset ? 8u : 7u));
	fflush(stderr);
	const int saved_stderr = dup(2);
	const int errfd = open(errors.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
	assert(saved_stderr >= 0 && errfd >= 0 && dup2(errfd, 2) == 2);
	if (crash) arena_stlog_crash_drain(); else arena_stlog_drain();
	fflush(stderr);
	const std::string once = read_file(path);
	// The opposite drain must respect the shared one-shot latch.
	if (crash) arena_stlog_drain(); else arena_stlog_crash_drain();
	fflush(stderr);
	assert(once == read_file(path));
	assert(dup2(saved_stderr, 2) == 2);
	close(saved_stderr); close(errfd); close(s_arena_crash_fd);
	s_arena_crash_fd = -1;
	const std::string err = read_file(errors);
	const bool saturated = head >= 3;
	for (const std::string &output : {once, err}) {
		assert((output.find("SATURATED") != std::string::npos) == saturated);
		assert((output.find("dropped count unknown (possibly zero)") != std::string::npos) == saturated);
		assert(output.find("DROPPED") == std::string::npos);
		assert(output.find("OVERFLOWED") == std::string::npos);
	}
	assert(err.find(crash ? "crash-drained" : "drained ") != std::string::npos);
	std::string expected;
	for (unsigned i = 0; i < head && i < 3; ++i) {
		char line[160];
		snprintf(line, sizeof(line), "ST #%u pc=0x%08x addr=0x%08x val=0x%08x sz=4 r24=0x68000100\n",
		    i, 0x50000000 + 4 * i, 0xf20 + 4 * i, 0x12345678 + i);
		expected += line;
	}
	const size_t start = once.find("ST #");
	if (head == 0) assert(start == std::string::npos);
	else {
		const size_t end = once.find("# SATURATED", start);
		assert(once.substr(start, end == std::string::npos ? end : end - start) == expected);
	}
	assert(g_arena_head == head && s_arena_overflow == 0);
	g_arena_ring = NULL;
	printf("PASS: %s\n", stem.c_str());
}

int main(int argc, char **argv)
{
	assert(argc == 2);
	for (bool crash : {false, true}) {
		for (unsigned head : {0u, 2u, 3u, 4u}) check_case(argv[1], crash, head, false, 0);
		for (unsigned head : {0u, 2u, 3u}) check_case(argv[1], crash, 3, true, head);
	}
	puts("PASS: TraceDB saturation 14 direct drain cases; no guest or codegen execution");
}
