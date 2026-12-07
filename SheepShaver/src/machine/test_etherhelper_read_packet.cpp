/*
 *  test_etherhelper_read_packet.cpp - Portable unit tests for the etherhelper
 *  framed packet reader (GitHub issue #2937).
 *
 *  Exercises the production etherhelper_read_packet() / etherhelper_read_packet_with()
 *  implementation in ../include/etherhelper_packet.h directly against:
 *    - valid lengths including the exact buffer boundary (sizeof(packet_buffer) - 2 = 2046)
 *    - overrun lengths (2047, 2048, 2049, 2050, 2051, 4096, 65535) with canary
 *      and heap-buffer bounds checks (ASan-clean)
 *    - partial/chunked pipe reads (1-byte header splits and multi-chunk payloads)
 *    - rejection return value (< 1) and latched stream state after rejection
 *      (no leftover payload bytes misparsed as the next length)
 *    - zero-length rejection, EOF/truncation, EINTR retries, hard read errors,
 *      and buffer-size edge cases
 */

#include "etherhelper_packet.h"

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <unistd.h>
#include <vector>

namespace {

static const size_t kEtherhelperBufSize = 2048;
static const size_t kMaxValidPayload = kEtherhelperBufSize - sizeof(uint16_t);
static const uint8_t kCanaryByte = 0xA5;

struct GuardedBuffer {
	uint8_t front_canary[32];
	alignas(uint16_t) uint8_t data[kEtherhelperBufSize];
	uint8_t back_canary[32];

	void init()
	{
		memset(front_canary, kCanaryByte, sizeof(front_canary));
		memset(data, 0xCC, sizeof(data));
		memset(back_canary, kCanaryByte, sizeof(back_canary));
	}

	bool canaries_intact() const
	{
		for (size_t i = 0; i < sizeof(front_canary); ++i) {
			if (front_canary[i] != kCanaryByte) {
				return false;
			}
		}
		for (size_t i = 0; i < sizeof(back_canary); ++i) {
			if (back_canary[i] != kCanaryByte) {
				return false;
			}
		}
		return true;
	}
};

static int g_failures = 0;
static int g_checks = 0;

#define CHECK(cond, ...)                                                          \
	do {                                                                          \
		++g_checks;                                                               \
		if (!(cond)) {                                                            \
			++g_failures;                                                         \
			fprintf(stderr, "FAIL [%s:%d]: ", __FILE__, __LINE__);                \
			fprintf(stderr, __VA_ARGS__);                                         \
			fputc('\n', stderr);                                                  \
		}                                                                         \
	} while (0)

static bool write_all(int fd, const void *buf, size_t len)
{
	const uint8_t *p = static_cast<const uint8_t *>(buf);
	size_t written = 0;
	while (written < len) {
		ssize_t n = ::write(fd, p + written, len - written);
		if (n < 0 && errno == EINTR) {
			continue;
		}
		if (n <= 0) {
			return false;
		}
		written += static_cast<size_t>(n);
	}
	return true;
}

static std::vector<uint8_t> make_frame(uint16_t declared_len, size_t actual_payload_bytes, uint8_t seed)
{
	std::vector<uint8_t> out(sizeof(uint16_t) + actual_payload_bytes);
	memcpy(out.data(), &declared_len, sizeof(uint16_t));
	for (size_t i = 0; i < actual_payload_bytes; ++i) {
		out[sizeof(uint16_t) + i] = static_cast<uint8_t>((seed + i * 13) & 0xFF);
	}
	return out;
}

static void test_valid_and_boundary_lengths_pipe()
{
	const uint16_t lengths[] = {1, 14, 60, 1514, 2045, static_cast<uint16_t>(kMaxValidPayload)};
	for (size_t i = 0; i < sizeof(lengths) / sizeof(lengths[0]); ++i) {
		const uint16_t len = lengths[i];
		int fds[2] = {-1, -1};
		CHECK(pipe(fds) == 0, "pipe() failed");
		if (fds[0] < 0) {
			continue;
		}

		std::vector<uint8_t> frame = make_frame(len, len, static_cast<uint8_t>(0x10 + i));
		CHECK(write_all(fds[1], frame.data(), frame.size()), "write_all failed for len=%u", len);
		close(fds[1]);

		GuardedBuffer buf;
		buf.init();
		EtherhelperStreamState state;
		const int ret = etherhelper_read_packet(fds[0], buf.data, sizeof(buf.data), &state, false);

		CHECK(ret == static_cast<int>(len),
			"valid len=%u: expected ret=%u, got %d", len, len, ret);
		CHECK(!state.broken, "valid len=%u: stream unexpectedly marked broken", len);
		CHECK(buf.canaries_intact(), "valid len=%u: buffer canary corrupted", len);

		uint16_t stored_len = 0;
		memcpy(&stored_len, buf.data, sizeof(stored_len));
		CHECK(stored_len == len, "valid len=%u: header stored %u", len, stored_len);
		CHECK(memcmp(buf.data + sizeof(uint16_t), frame.data() + sizeof(uint16_t), len) == 0,
			"valid len=%u: payload mismatch", len);

		close(fds[0]);
	}

	// Two consecutive valid frames on the same pipe, including exact boundary 2046.
	int fds[2] = {-1, -1};
	CHECK(pipe(fds) == 0, "pipe() failed for consecutive valid frames");
	if (fds[0] >= 0) {
		std::vector<uint8_t> f1 = make_frame(1514, 1514, 0x21);
		std::vector<uint8_t> f2 = make_frame(static_cast<uint16_t>(kMaxValidPayload), kMaxValidPayload, 0x77);
		CHECK(write_all(fds[1], f1.data(), f1.size()), "write f1 failed");
		CHECK(write_all(fds[1], f2.data(), f2.size()), "write f2 failed");
		close(fds[1]);

		std::unique_ptr<uint8_t[]> heap_buf(new uint8_t[kEtherhelperBufSize]);
		EtherhelperStreamState state;

		int r1 = etherhelper_read_packet(fds[0], heap_buf.get(), kEtherhelperBufSize, &state, false);
		CHECK(r1 == 1514, "consecutive f1: expected 1514, got %d", r1);
		CHECK(!state.broken, "consecutive f1: stream broken");
		CHECK(memcmp(heap_buf.get() + 2, f1.data() + 2, 1514) == 0, "consecutive f1 payload mismatch");

		int r2 = etherhelper_read_packet(fds[0], heap_buf.get(), kEtherhelperBufSize, &state, false);
		CHECK(r2 == static_cast<int>(kMaxValidPayload),
			"consecutive f2: expected %zu, got %d", kMaxValidPayload, r2);
		CHECK(!state.broken, "consecutive f2: stream broken");
		CHECK(memcmp(heap_buf.get() + 2, f2.data() + 2, kMaxValidPayload) == 0,
			"consecutive f2 payload mismatch");

		close(fds[0]);
	}
}

static void test_overrun_lengths_rejected_and_stream_latched()
{
	const uint16_t bad_lengths[] = {2047, 2048, 2049, 2050, 2051, 4096, 65535};
	for (size_t i = 0; i < sizeof(bad_lengths) / sizeof(bad_lengths[0]); ++i) {
		const uint16_t bad_len = bad_lengths[i];
		int fds[2] = {-1, -1};
		CHECK(pipe(fds) == 0, "pipe() failed for bad_len=%u", bad_len);
		if (fds[0] < 0) {
			continue;
		}

		// Craft payload bytes whose first 2 bytes look like a valid 64-byte frame
		// header so an unlatched/undrained stream would misparse them as a new frame.
		const size_t payload_written = (bad_len < 3000) ? static_cast<size_t>(bad_len) : 3000u;
		std::vector<uint8_t> frame(sizeof(uint16_t) + payload_written, 0x5A);
		memcpy(frame.data(), &bad_len, sizeof(uint16_t));
		const uint16_t decoy_len = 64;
		memcpy(frame.data() + sizeof(uint16_t), &decoy_len, sizeof(uint16_t));

		CHECK(write_all(fds[1], frame.data(), frame.size()),
			"write_all failed for bad_len=%u", bad_len);
		close(fds[1]);

		// Test with stack canary buffer AND count real read() calls.
		GuardedBuffer buf;
		buf.init();
		EtherhelperStreamState state;
		size_t read_calls_first = 0;
		const int r1 = etherhelper_read_packet_with(
			fds[0],
			buf.data,
			sizeof(buf.data),
			&state,
			[&read_calls_first](int f, void *dst, size_t len) -> ssize_t {
				++read_calls_first;
				return ::read(f, dst, len);
			},
			false);

		CHECK(r1 < 1, "bad_len=%u: expected rejection (< 1), got %d", bad_len, r1);
		CHECK(buf.canaries_intact(),
			"bad_len=%u: BUFFER OVERRUN detected (canary corrupted)!", bad_len);
		CHECK(state.broken, "bad_len=%u: stream must be marked broken after rejection", bad_len);
		CHECK(read_calls_first == 1,
			"bad_len=%u: expected 1 header read before rejection, got %zu",
			bad_len, read_calls_first);

		uint16_t stored_len = 0xFFFF;
		memcpy(&stored_len, buf.data, sizeof(stored_len));
		CHECK(stored_len == 0,
			"bad_len=%u: packet_buffer header should be cleared on rejection, got %u",
			bad_len, stored_len);

		// A subsequent call on the same stream must immediately fail without reading
		// any leftover payload bytes (must NOT misparse decoy_len=64 as a valid frame).
		size_t read_calls_second = 0;
		const int r2 = etherhelper_read_packet_with(
			fds[0],
			buf.data,
			sizeof(buf.data),
			&state,
			[&read_calls_second](int f, void *dst, size_t len) -> ssize_t {
				++read_calls_second;
				return ::read(f, dst, len);
			},
			false);
		CHECK(r2 < 1,
			"bad_len=%u: second call after rejection returned %d (stale payload misread?)",
			bad_len, r2);
		CHECK(read_calls_second == 0,
			"bad_len=%u: second call issued %zu reads on broken stream",
			bad_len, read_calls_second);

		// Confirm the decoy bytes were never consumed from the pipe.
		uint16_t remaining_head = 0;
		const ssize_t peek_n = ::read(fds[0], &remaining_head, sizeof(remaining_head));
		CHECK(peek_n == static_cast<ssize_t>(sizeof(remaining_head)) && remaining_head == decoy_len,
			"bad_len=%u: unexpected pipe position after rejection (n=%zd head=%u)",
			bad_len, peek_n, remaining_head);

		close(fds[0]);

		// Also run against an exact-sized heap allocation so AddressSanitizer catches
		// even a 1-byte overrun immediately.
		int fds2[2] = {-1, -1};
		CHECK(pipe(fds2) == 0, "pipe2() failed for bad_len=%u", bad_len);
		if (fds2[0] >= 0) {
			CHECK(write_all(fds2[1], frame.data(), frame.size()),
				"write_all(2) failed for bad_len=%u", bad_len);
			close(fds2[1]);

			std::unique_ptr<uint8_t[]> exact_heap(new uint8_t[kEtherhelperBufSize]);
			memset(exact_heap.get(), 0xCC, kEtherhelperBufSize);
			EtherhelperStreamState state2;
			const int rh = etherhelper_read_packet(
				fds2[0], exact_heap.get(), kEtherhelperBufSize, &state2, false);
			CHECK(rh < 1, "bad_len=%u (heap): expected < 1, got %d", bad_len, rh);
			CHECK(state2.broken, "bad_len=%u (heap): stream not marked broken", bad_len);
			close(fds2[0]);
		}
	}
}

static void test_partial_and_chunked_reads()
{
	// 1. Deterministic chunked reader across various chunk sizes including 1-byte reads.
	const size_t chunks[] = {1, 2, 3, 7, 511, 1024};
	const uint16_t lengths[] = {1, 64, static_cast<uint16_t>(kMaxValidPayload)};

	for (size_t ci = 0; ci < sizeof(chunks) / sizeof(chunks[0]); ++ci) {
		const size_t max_chunk = chunks[ci];
		for (size_t li = 0; li < sizeof(lengths) / sizeof(lengths[0]); ++li) {
			const uint16_t len = lengths[li];
			std::vector<uint8_t> wire = make_frame(len, len, static_cast<uint8_t>(0x30 + ci + li));
			size_t pos = 0;
			size_t calls = 0;

			GuardedBuffer buf;
			buf.init();
			EtherhelperStreamState state;
			const int ret = etherhelper_read_packet_with(
				0,
				buf.data,
				sizeof(buf.data),
				&state,
				[&](int, void *dst, size_t want) -> ssize_t {
					++calls;
					if (pos >= wire.size()) {
						return 0;
					}
					size_t avail = wire.size() - pos;
					size_t take = want;
					if (take > max_chunk) {
						take = max_chunk;
					}
					if (take > avail) {
						take = avail;
					}
					memcpy(dst, wire.data() + pos, take);
					pos += take;
					return static_cast<ssize_t>(take);
				},
				false);

			CHECK(ret == static_cast<int>(len),
				"chunk=%zu len=%u: expected %u, got %d", max_chunk, len, len, ret);
			CHECK(pos == wire.size(),
				"chunk=%zu len=%u: consumed %zu of %zu", max_chunk, len, pos, wire.size());
			CHECK(!state.broken, "chunk=%zu len=%u: stream broken", max_chunk, len);
			CHECK(buf.canaries_intact(), "chunk=%zu len=%u: canary corrupted", max_chunk, len);
			CHECK(memcmp(buf.data + 2, wire.data() + 2, len) == 0,
				"chunk=%zu len=%u: payload mismatch", max_chunk, len);
		}
	}

	// 2. Fragmented 1-byte header reads on overrun lengths (the original bug
	//    returned 1 instead of < 1 when the 2-byte length arrived in two reads).
	const uint16_t bad_lengths[] = {2047, 2048, 2049, 2050, 2051, 65535};
	for (size_t i = 0; i < sizeof(bad_lengths) / sizeof(bad_lengths[0]); ++i) {
		const uint16_t bad_len = bad_lengths[i];
		std::vector<uint8_t> wire = make_frame(bad_len, 2100, 0x99);
		size_t pos = 0;
		size_t calls = 0;

		GuardedBuffer buf;
		buf.init();
		EtherhelperStreamState state;
		const int ret = etherhelper_read_packet_with(
			0,
			buf.data,
			sizeof(buf.data),
			&state,
			[&](int, void *dst, size_t want) -> ssize_t {
				++calls;
				if (pos >= wire.size()) {
					return 0;
				}
				size_t take = want > 1 ? 1 : want;
				memcpy(dst, wire.data() + pos, take);
				pos += take;
				return static_cast<ssize_t>(take);
			},
			false);

		CHECK(ret < 1, "frag-1 bad_len=%u: expected < 1, got %d", bad_len, ret);
		CHECK(calls == 2, "frag-1 bad_len=%u: expected 2 header reads, got %zu", bad_len, calls);
		CHECK(pos == 2, "frag-1 bad_len=%u: expected 2 bytes consumed, got %zu", bad_len, pos);
		CHECK(buf.canaries_intact(), "frag-1 bad_len=%u: canary corrupted", bad_len);
		CHECK(state.broken, "frag-1 bad_len=%u: stream not broken", bad_len);
	}

	// 3. Real POSIX pipe with byte-split writes (1 + 1 header + chunked payload).
	int fds[2] = {-1, -1};
	CHECK(pipe(fds) == 0, "pipe() failed for real split-write test");
	if (fds[0] >= 0) {
		std::vector<uint8_t> wire = make_frame(static_cast<uint16_t>(kMaxValidPayload), kMaxValidPayload, 0x55);
		CHECK(write_all(fds[1], wire.data(), 1), "split write hdr[0]");
		CHECK(write_all(fds[1], wire.data() + 1, 1), "split write hdr[1]");
		CHECK(write_all(fds[1], wire.data() + 2, 500), "split write payload part 1");
		CHECK(write_all(fds[1], wire.data() + 502, wire.size() - 502), "split write payload part 2");
		close(fds[1]);

		GuardedBuffer buf;
		buf.init();
		EtherhelperStreamState state;
		const int ret = etherhelper_read_packet(fds[0], buf.data, sizeof(buf.data), &state, false);
		CHECK(ret == static_cast<int>(kMaxValidPayload),
			"real split pipe: expected %zu, got %d", kMaxValidPayload, ret);
		CHECK(!state.broken, "real split pipe: stream broken");
		CHECK(buf.canaries_intact(), "real split pipe: canary corrupted");
		CHECK(memcmp(buf.data + 2, wire.data() + 2, kMaxValidPayload) == 0,
			"real split pipe: payload mismatch");
		close(fds[0]);
	}
}

static void test_zero_length_rejected()
{
	int fds[2] = {-1, -1};
	CHECK(pipe(fds) == 0, "pipe() failed for zero-length test");
	if (fds[0] < 0) {
		return;
	}

	std::vector<uint8_t> zero_hdr = make_frame(0, 0, 0);
	std::vector<uint8_t> next_valid = make_frame(64, 64, 0x44);
	CHECK(write_all(fds[1], zero_hdr.data(), zero_hdr.size()), "write zero_hdr");
	CHECK(write_all(fds[1], next_valid.data(), next_valid.size()), "write next_valid");
	close(fds[1]);

	GuardedBuffer buf;
	buf.init();
	EtherhelperStreamState state;
	const int r1 = etherhelper_read_packet(fds[0], buf.data, sizeof(buf.data), &state, false);
	CHECK(r1 < 1, "zero length: expected < 1, got %d", r1);
	CHECK(r1 == -1, "zero length: expected -1 (invalid length, not EOF 0), got %d", r1);
	CHECK(state.broken, "zero length: stream must be marked broken");
	CHECK(buf.canaries_intact(), "zero length: canary corrupted");

	const int r2 = etherhelper_read_packet(fds[0], buf.data, sizeof(buf.data), &state, false);
	CHECK(r2 < 1, "zero length: second call must remain rejected, got %d", r2);

	close(fds[0]);
}

static void test_eof_truncation_and_errors()
{
	// Clean EOF at byte 0.
	{
		int fds[2] = {-1, -1};
		CHECK(pipe(fds) == 0, "pipe() failed for EOF");
		if (fds[0] >= 0) {
			close(fds[1]);
			GuardedBuffer buf;
			buf.init();
			EtherhelperStreamState state;
			int ret = etherhelper_read_packet(fds[0], buf.data, sizeof(buf.data), &state, false);
			CHECK(ret == 0, "clean EOF: expected 0, got %d", ret);
			CHECK(state.broken, "clean EOF: stream should be marked broken");
			int ret2 = etherhelper_read_packet(fds[0], buf.data, sizeof(buf.data), &state, false);
			CHECK(ret2 == -1, "post-EOF call: expected -1, got %d", ret2);
			close(fds[0]);
		}
	}

	// Truncated 1-byte header then EOF.
	{
		int fds[2] = {-1, -1};
		CHECK(pipe(fds) == 0, "pipe() failed for truncated header");
		if (fds[0] >= 0) {
			uint8_t one = 0x40;
			CHECK(write_all(fds[1], &one, 1), "write 1 header byte");
			close(fds[1]);
			GuardedBuffer buf;
			buf.init();
			EtherhelperStreamState state;
			int ret = etherhelper_read_packet(fds[0], buf.data, sizeof(buf.data), &state, false);
			CHECK(ret == 0, "truncated header EOF: expected 0, got %d", ret);
			CHECK(state.broken, "truncated header EOF: stream should be marked broken");
			close(fds[0]);
		}
	}

	// Truncated payload (declared 100, only 37 bytes sent then EOF).
	{
		int fds[2] = {-1, -1};
		CHECK(pipe(fds) == 0, "pipe() failed for truncated payload");
		if (fds[0] >= 0) {
			std::vector<uint8_t> trunc = make_frame(100, 37, 0x11);
			CHECK(write_all(fds[1], trunc.data(), trunc.size()), "write truncated payload");
			close(fds[1]);
			GuardedBuffer buf;
			buf.init();
			EtherhelperStreamState state;
			int ret = etherhelper_read_packet(fds[0], buf.data, sizeof(buf.data), &state, false);
			CHECK(ret == 0, "truncated payload EOF: expected 0, got %d", ret);
			CHECK(state.broken, "truncated payload EOF: stream should be marked broken");
			uint16_t stored = 0xFFFF;
			memcpy(&stored, buf.data, sizeof(stored));
			CHECK(stored == 0, "truncated payload EOF: header not cleared (%u)", stored);
			close(fds[0]);
		}
	}

	// Transient EINTR mid-header and mid-payload must retry and succeed.
	{
		std::vector<uint8_t> wire = make_frame(48, 48, 0x62);
		size_t pos = 0;
		int step = 0;
		GuardedBuffer buf;
		buf.init();
		EtherhelperStreamState state;
		int ret = etherhelper_read_packet_with(
			0,
			buf.data,
			sizeof(buf.data),
			&state,
			[&](int, void *dst, size_t want) -> ssize_t {
				++step;
				if (step == 1 || step == 3 || step == 5) {
					errno = EINTR;
					return -1;
				}
				size_t take = want > 1 ? (step == 2 ? 1 : (want > 16 ? 16 : want)) : want;
				memcpy(dst, wire.data() + pos, take);
				pos += take;
				return static_cast<ssize_t>(take);
			},
			false);
		CHECK(ret == 48, "EINTR retry: expected 48, got %d", ret);
		CHECK(!state.broken, "EINTR retry: stream should stay healthy");
		CHECK(memcmp(buf.data + 2, wire.data() + 2, 48) == 0, "EINTR retry: payload mismatch");
	}

	// Hard read error (EIO) returns -1 and latches stream broken.
	{
		GuardedBuffer buf;
		buf.init();
		EtherhelperStreamState state;
		int ret = etherhelper_read_packet_with(
			0,
			buf.data,
			sizeof(buf.data),
			&state,
			[](int, void *, size_t) -> ssize_t {
				errno = EIO;
				return -1;
			},
			false);
		CHECK(ret == -1, "EIO error: expected -1, got %d", ret);
		CHECK(state.broken, "EIO error: stream should be marked broken");
	}

	// Misbehaving read returning > want must be rejected without overflowing.
	{
		GuardedBuffer buf;
		buf.init();
		EtherhelperStreamState state;
		int ret = etherhelper_read_packet_with(
			0,
			buf.data,
			sizeof(buf.data),
			&state,
			[](int, void *, size_t want) -> ssize_t {
				return static_cast<ssize_t>(want + 10);
			},
			false);
		CHECK(ret == -1, "oversized read return: expected -1, got %d", ret);
		CHECK(state.broken, "oversized read return: stream should be marked broken");
		CHECK(buf.canaries_intact(), "oversized read return: canary corrupted");
	}
}

static void test_buffer_edge_cases_and_reset()
{
	uint8_t tiny[2] = {0, 0};
	EtherhelperStreamState state;

	CHECK(etherhelper_read_packet(-1, NULL, kEtherhelperBufSize, &state, false) == -1,
		"NULL buffer must return -1");
	CHECK(state.broken, "NULL buffer must latch broken");

	state.reset();
	CHECK(etherhelper_read_packet(-1, tiny, 0, &state, false) == -1, "buf_size=0 must return -1");

	state.reset();
	CHECK(etherhelper_read_packet(-1, tiny, 1, &state, false) == -1, "buf_size=1 must return -1");

	state.reset();
	CHECK(etherhelper_read_packet(-1, tiny, 2, &state, false) == -1, "buf_size=2 must return -1");

	// After reset(), a new healthy pipe works normally.
	state.reset();
	int fds[2] = {-1, -1};
	CHECK(pipe(fds) == 0, "pipe() failed after reset");
	if (fds[0] >= 0) {
		std::vector<uint8_t> wire = make_frame(32, 32, 0xAB);
		CHECK(write_all(fds[1], wire.data(), wire.size()), "write after reset");
		close(fds[1]);
		GuardedBuffer buf;
		buf.init();
		int ret = etherhelper_read_packet(fds[0], buf.data, sizeof(buf.data), &state, false);
		CHECK(ret == 32, "read after reset: expected 32, got %d", ret);
		CHECK(!state.broken, "read after reset: stream should stay healthy");
		close(fds[0]);
	}
}

static void test_invalid_fd_and_null_state()
{
	// fd = -1 with a valid buffer triggers EBADF from ::read(), returns -1,
	// clears the header, preserves canaries, and latches state.broken.
	{
		GuardedBuffer buf;
		buf.init();
		EtherhelperStreamState state;
		const int ret = etherhelper_read_packet(-1, buf.data, sizeof(buf.data), &state, false);
		const int saved_errno = errno;
		CHECK(ret == -1, "fd=-1 with valid buffer: expected -1, got %d", ret);
		CHECK(saved_errno == EBADF, "fd=-1 with valid buffer: expected EBADF, got %d", saved_errno);
		CHECK(state.broken, "fd=-1 with valid buffer: stream must be marked broken");
		CHECK(buf.canaries_intact(), "fd=-1 with valid buffer: canary corrupted");
		uint16_t stored = 0xFFFF;
		memcpy(&stored, buf.data, sizeof(stored));
		CHECK(stored == 0, "fd=-1 with valid buffer: header not cleared (%u)", stored);
	}

	// state == nullptr: valid frame over a real pipe succeeds cleanly.
	{
		int fds[2] = {-1, -1};
		CHECK(pipe(fds) == 0, "pipe() failed for null-state valid frame");
		if (fds[0] >= 0) {
			std::vector<uint8_t> wire = make_frame(64, 64, 0x51);
			CHECK(write_all(fds[1], wire.data(), wire.size()), "write null-state valid frame");
			close(fds[1]);
			GuardedBuffer buf;
			buf.init();
			const int ret = etherhelper_read_packet(fds[0], buf.data, sizeof(buf.data), nullptr, false);
			CHECK(ret == 64, "null-state valid frame: expected 64, got %d", ret);
			CHECK(buf.canaries_intact(), "null-state valid frame: canary corrupted");
			CHECK(memcmp(buf.data + 2, wire.data() + 2, 64) == 0,
				"null-state valid frame: payload mismatch");
			close(fds[0]);
		}
	}

	// state == nullptr: oversize frame is rejected safely without overrun or null deref.
	{
		int fds[2] = {-1, -1};
		CHECK(pipe(fds) == 0, "pipe() failed for null-state oversize frame");
		if (fds[0] >= 0) {
			std::vector<uint8_t> wire = make_frame(2047, 2047, 0x7E);
			CHECK(write_all(fds[1], wire.data(), wire.size()), "write null-state oversize frame");
			close(fds[1]);
			GuardedBuffer buf;
			buf.init();
			const int ret = etherhelper_read_packet(fds[0], buf.data, sizeof(buf.data), nullptr, false);
			CHECK(ret == -1, "null-state oversize frame: expected -1, got %d", ret);
			CHECK(buf.canaries_intact(), "null-state oversize frame: canary corrupted");
			uint16_t stored = 0xFFFF;
			memcpy(&stored, buf.data, sizeof(stored));
			CHECK(stored == 0, "null-state oversize frame: header not cleared (%u)", stored);
			close(fds[0]);
		}
	}

	// state == nullptr: invalid fd and invalid buffer arguments return -1 cleanly.
	{
		GuardedBuffer buf;
		buf.init();
		CHECK(etherhelper_read_packet(-1, buf.data, sizeof(buf.data), nullptr, false) == -1,
			"null-state fd=-1 must return -1");
		CHECK(etherhelper_read_packet(-1, nullptr, kEtherhelperBufSize, nullptr, false) == -1,
			"null-state NULL buffer must return -1");
		CHECK(etherhelper_read_packet(-1, buf.data, 2, nullptr, false) == -1,
			"null-state buf_size=2 must return -1");
	}
}

} // namespace

int main()
{
	test_valid_and_boundary_lengths_pipe();
	test_overrun_lengths_rejected_and_stream_latched();
	test_partial_and_chunked_reads();
	test_zero_length_rejected();
	test_eof_truncation_and_errors();
	test_buffer_edge_cases_and_reset();
	test_invalid_fd_and_null_state();

	if (g_failures != 0) {
		fprintf(stderr, "test_etherhelper_read_packet: %d/%d checks FAILED\n",
			g_failures, g_checks);
		return 1;
	}
	printf("test_etherhelper_read_packet: all %d checks passed\n", g_checks);
	return 0;
}
