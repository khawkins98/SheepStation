/*
 * Passive real-VDE peer for #891 guest-traffic qualification.
 *
 * This intentionally observes switch traffic rather than emulator counters: a
 * host-side send says nothing about whether Mac OS opened its driver or authored
 * a frame. The fixed 52:54:00:12:34:56 source is SheepShaver's existing VDE MAC.
 */
#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

extern "C" {
#include <libvdeplug.h>
}

static uint16_t read_be16(const uint8_t *p)
{
	return (uint16_t)((p[0] << 8) | p[1]);
}

static bool is_appleshare_nbp_lookup(const uint8_t *frame, ssize_t length,
	const uint8_t *guest_mac)
{
	static const uint8_t appletalk_broadcast[6] = {0x09, 0x00, 0x07, 0xff, 0xff, 0xff};
	static const uint8_t appletalk_snap[8] = {
		0xaa, 0xaa, 0x03, 0x08, 0x00, 0x07, 0x80, 0x9b,
	};
	/* This is the measured Mac OS 8.6 Chooser lookup, not a generic
	 * guest-traffic predicate: 42-byte 802.3 payload, AppleTalk SNAP/DDP,
	 * broadcast NBP lookup, entity "=:AFPServer@*". The exact shape keeps a
	 * background guest packet from satisfying either UI-triggered phase. */
	return length == 60 &&
		memcmp(frame, appletalk_broadcast, sizeof(appletalk_broadcast)) == 0 &&
		memcmp(frame + 6, guest_mac, 6) == 0 &&
		read_be16(frame + 12) == 42 &&
		memcmp(frame + 14, appletalk_snap, sizeof(appletalk_snap)) == 0 &&
		read_be16(frame + 22) == 34 &&
		frame[30] == 0xff && frame[32] == 0x02 && frame[34] == 0x02 &&
		frame[35] == 0x21 && frame[42] == 0x01 && frame[43] == '=' &&
		frame[44] == 0x09 && memcmp(frame + 45, "AFPServer", 9) == 0 &&
		frame[54] == 0x01 && frame[55] == '*';
}

static int64_t monotonic_ms()
{
	struct timespec now;
	if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
		return -1;
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

int main(int argc, char **argv)
{
	if (argc < 3 || argc > 4) {
		fprintf(stderr,
			"usage: %s VDE_SOCKET TIMEOUT_SECONDS [--first|--echo-first]\n",
			argv[0]);
		return 2;
	}
	const bool stop_after_first = argc == 4;
	const bool echo_first = argc == 4 && strcmp(argv[3], "--echo-first") == 0;
	if (argc == 4 && !echo_first && strcmp(argv[3], "--first") != 0) {
		fprintf(stderr, "unknown mode: %s\n", argv[3]);
		return 2;
	}
	char *end = NULL;
	long timeout_s = strtol(argv[2], &end, 10);
	/* Five minutes bounds an unattended acceptance run while leaving enough time
	 * for a classic Mac OS network control panel to finish reconfiguration. */
	if (end == argv[2] || *end != '\0' || timeout_s < 1 || timeout_s > 300) {
		fprintf(stderr, "TIMEOUT_SECONDS must be between 1 and 300\n");
		return 2;
	}

	struct vde_open_args args = {0, NULL, 0700};
	VDECONN *conn = vde_open(argv[1], (char *)"newsheep-guest-peer", &args);
	if (conn == NULL) {
		perror("vde_open");
		return 3;
	}

	const uint8_t guest_mac[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x56};
	const uint8_t peer_mac[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x57};
	unsigned frames = 0;
	unsigned guest_frames = 0;
	unsigned nbp_lookups = 0;
	struct pollfd pfd = {vde_datafd(conn), POLLIN, 0};
	const int64_t started_ms = monotonic_ms();
	if (started_ms < 0) {
		perror("clock_gettime");
		vde_close(conn);
		return 3;
	}
	const int64_t deadline_ms = started_ms + timeout_s * 1000;
	while (monotonic_ms() < deadline_ms) {
		const int64_t remaining_ms = deadline_ms - monotonic_ms();
		int ready = poll(&pfd, 1, remaining_ms < 100 ? (int)remaining_ms : 100);
		if (ready < 0 && errno == EINTR)
			continue;
		if (ready < 0) {
			perror("poll");
			vde_close(conn);
			return 3;
		}
		if (ready == 0)
			continue;
		uint8_t frame[2048];
		ssize_t length = vde_recv(conn, frame, sizeof(frame), 0);
		if (length < 0) {
			perror("vde_recv");
			vde_close(conn);
			return 3;
		}
		if (length < 14)
			continue;
		++frames;
		if (memcmp(frame + 6, guest_mac, sizeof(guest_mac)) == 0)
			++guest_frames;
		if (is_appleshare_nbp_lookup(frame, length, guest_mac)) {
			++nbp_lookups;
			fprintf(stderr,
				"VDE-GUEST-PEER source=guest protocol=nbp-lookup frame=%u "
				"length=%zd type_or_length=0x%04x "
				"dst=%02x:%02x:%02x:%02x:%02x:%02x prefix=",
				nbp_lookups, length, read_be16(frame + 12), frame[0], frame[1],
				frame[2], frame[3], frame[4], frame[5]);
			for (ssize_t i = 0; i < length && i < 60; ++i)
				fprintf(stderr, "%02x", frame[i]);
			fprintf(stderr, "\n");
			if (echo_first && nbp_lookups == 1) {
				/* Preserve the guest-authored 802.2 payload, but make the link
				 * addresses an unambiguous peer-to-guest delivery. This is not a
				 * protocol-server claim; it proves the recovered inbound path reaches
				 * the guest driver without forging a service response. */
				memcpy(frame, guest_mac, sizeof(guest_mac));
				memcpy(frame + 6, peer_mac, sizeof(peer_mac));
				ssize_t sent = vde_send(conn, frame, (size_t)length, 0);
				if (sent != length) {
					if (sent < 0)
						perror("vde_send");
					else
						fprintf(stderr, "vde_send: short write %zd/%zd\n", sent, length);
					vde_close(conn);
					return 3;
				}
				fprintf(stderr,
					"VDE-GUEST-PEER echo=sent length=%zd source=52:54:00:12:34:57\n",
					length);
			}
			if (stop_after_first)
				break;
		}
	}
	fprintf(stderr,
		"VDE-GUEST-PEER summary frames=%u guest_frames=%u nbp_lookups=%u\n",
		frames, guest_frames, nbp_lookups);
	vde_close(conn);
	return nbp_lookups > 0 ? 0 : 4;
}
