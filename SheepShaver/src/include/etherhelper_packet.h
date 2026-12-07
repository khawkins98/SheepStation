/*
 *  etherhelper_packet.h - Framed packet reader for the macOS etherhelper pipe.
 *
 *  Wire framing (shared/MacOSX/etherhelpertool.c):
 *    [2-byte host-endian unsigned short length][payload bytes]
 *  stored in-place inside packet_buffer[0..buffer_size-1] so
 *  ether_do_interrupt() can read the 2-byte length at packet_buffer[0..1] and
 *  the payload at packet_buffer + 2.
 *
 *  Stream recovery policy on invalid length (pkt_len == 0 or
 *  pkt_len > buffer_size - 2) or read error / EOF:
 *    Clear the 2-byte length slot, latch state->broken = true, and return < 1
 *    (-1 on invalid length or read error, 0 on EOF) without reading payload
 *    bytes.
 *
 *  Why latch/drop rather than drain:
 *    1. The etherhelper pipe has no framing magic or delimiter and
 *       open_ether_helper() leaves fd blocking. On a desynchronised stream
 *       (e.g. a garbage length of 65535), attempting to drain pkt_len bytes
 *       would either block indefinitely or consume unrelated frames and still
 *       land mid-frame.
 *    2. receive_func() in shared/Unix/ether_unix.cpp already breaks out of its
 *       receive loop on any read_packet() < 1 and has no helper-restart path;
 *       etherhelpertool.c mirrors this by exiting on an oversize length
 *       (fret = -6; break).
 *    3. Latching in reader state instead of calling close(fd) from the receive
 *       thread avoids an fd-reuse race with ether_write() on the CPU thread;
 *       ether_exit() closes fd after joining the receive thread.
 *    4. Even if a caller ignores the error and invokes the reader again, the
 *       latched broken state returns -1 immediately without calling read(), so
 *       leftover payload bytes can never be misparsed as the next length.
 *
 *  Deliberate limit: validates the host buffer bound (pkt_len + 2 <= buffer_size,
 *  i.e. 2046 payload bytes for packet_buffer[2048]) and does not enforce the
 *  1514-byte guest Ethernet MTU (tracked separately as REPORTED in #2937).
 */
#ifndef ETHERHELPER_PACKET_H
#define ETHERHELPER_PACKET_H

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <sys/types.h>
#include <unistd.h>

static_assert(sizeof(unsigned short) == sizeof(uint16_t),
	"etherhelper protocol assumes 16-bit unsigned short length header");
static_assert(sizeof(int) >= 4,
	"etherhelper_read_packet return type must represent full uint16_t lengths");

struct EtherhelperStreamState {
	bool broken;

	EtherhelperStreamState() : broken(false) {}
	void reset() { broken = false; }
};

template <typename ReadFn>
inline int etherhelper_read_packet_with(
	int fd,
	uint8_t *packet_buffer,
	size_t buffer_size,
	EtherhelperStreamState *state,
	ReadFn read_fn,
	bool log_errors = true)
{
	static const size_t kHeaderBytes = sizeof(uint16_t);

	if (state != NULL && state->broken) {
		return -1;
	}

	if (packet_buffer == NULL || buffer_size <= kHeaderBytes) {
		if (state != NULL) {
			state->broken = true;
		}
		return -1;
	}

	// Phase 1: read the 2-byte length header completely before inspecting it.
	size_t index = 0;
	while (index < kHeaderBytes) {
		const size_t want = kHeaderBytes - index;
		errno = 0;
		const ssize_t n = read_fn(fd, packet_buffer + index, want);
		if (n < 0 && errno == EINTR) {
			continue;
		}
		if (n < 1 || static_cast<size_t>(n) > want) {
			if (log_errors) {
				fprintf(stderr, "read_packet: read() returned %zd.\n", n);
			}
			memset(packet_buffer, 0, kHeaderBytes);
			if (state != NULL) {
				state->broken = true;
			}
			return (n == 0) ? 0 : -1;
		}
		index += static_cast<size_t>(n);
	}

	uint16_t pkt_len = 0;
	memcpy(&pkt_len, packet_buffer, kHeaderBytes);

	// Subtract kHeaderBytes from buffer_size (guaranteed > kHeaderBytes above)
	// so the upper-bound check cannot overflow. Reject 0 as well as oversize
	// lengths before attempting any payload read.
	const size_t max_payload = buffer_size - kHeaderBytes;
	if (pkt_len == 0 || static_cast<size_t>(pkt_len) > max_payload) {
		if (log_errors) {
			fprintf(stderr, "read_packet: pkt_len (%u) invalid (max %zu).\n",
				static_cast<unsigned>(pkt_len), max_payload);
		}
		memset(packet_buffer, 0, kHeaderBytes);
		if (state != NULL) {
			state->broken = true;
		}
		return -1;
	}

	// Phase 2: read exactly pkt_len payload bytes into packet_buffer[2..].
	const size_t total_bytes = kHeaderBytes + static_cast<size_t>(pkt_len);
	while (index < total_bytes) {
		const size_t want = total_bytes - index;
		errno = 0;
		const ssize_t n = read_fn(fd, packet_buffer + index, want);
		if (n < 0 && errno == EINTR) {
			continue;
		}
		if (n < 1 || static_cast<size_t>(n) > want) {
			if (log_errors) {
				fprintf(stderr, "read_packet: read() returned %zd.\n", n);
			}
			memset(packet_buffer, 0, kHeaderBytes);
			if (state != NULL) {
				state->broken = true;
			}
			return (n == 0) ? 0 : -1;
		}
		index += static_cast<size_t>(n);
	}

	return static_cast<int>(pkt_len);
}

inline int etherhelper_read_packet(
	int fd,
	uint8_t *packet_buffer,
	size_t buffer_size,
	EtherhelperStreamState *state,
	bool log_errors = true)
{
	return etherhelper_read_packet_with(
		fd,
		packet_buffer,
		buffer_size,
		state,
		[](int f, void *dst, size_t len) -> ssize_t {
			return ::read(f, dst, len);
		},
		log_errors);
}

#endif
