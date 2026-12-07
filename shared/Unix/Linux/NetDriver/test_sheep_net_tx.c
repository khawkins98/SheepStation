#define _GNU_SOURCE

/*
 * Minimal userspace transmit/capture probe for the sheep_net kernel module.
 *
 * Copyright (C) 2026 NewSheep contributors
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/if_ether.h>
#include <linux/if_packet.h>
#include <linux/sockios.h>
#include <net/if.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#define FRAME_SIZE 60
#define IFNAME_SIZE 20

static const unsigned char transmit_address[6] = {0x02, 0x89, 0x00, 0x00, 0x00, 0x01};
static const unsigned char peer_address[6] = {0x02, 0x89, 0x00, 0x00, 0x00, 0x02};
static const unsigned char fake_address[6] = {0x02, 0x89, 0x00, 0x00, 0x00, 0x03};

static int open_capture(const char *interface_name)
{
	struct sockaddr_ll address = {0};
	unsigned int interface_index;
	int fd;

	interface_index = if_nametoindex(interface_name);
	if (interface_index == 0) {
		perror("resolve capture interface");
		return -1;
	}
	fd = socket(AF_PACKET, SOCK_RAW, htons(ETH_P_ALL));
	if (fd < 0) {
		perror("open capture socket");
		return -1;
	}
	address.sll_family = AF_PACKET;
	address.sll_protocol = htons(ETH_P_ALL);
	address.sll_ifindex = (int)interface_index;
	if (bind(fd, (struct sockaddr *)&address, sizeof(address)) < 0) {
		perror("bind capture socket");
		close(fd);
		return -1;
	}
	return fd;
}

static int capture_expected_frame(int fd, const unsigned char *expected)
{
	unsigned char received[2048];
	struct pollfd descriptor = {.fd = fd, .events = POLLIN};
	ssize_t size;
	int ready;

	for (;;) {
		ready = poll(&descriptor, 1, 5000);
		if (ready < 0 && errno == EINTR)
			continue;
		if (ready <= 0) {
			if (ready == 0)
				fprintf(stderr, "timed out waiting for peer frame\n");
			else
				perror("poll peer frame");
			return -1;
		}
		size = recv(fd, received, sizeof(received), 0);
		if (size < 0 && errno == EINTR)
			continue;
		if (size < 0) {
			perror("capture peer frame");
			return -1;
		}
		if (size >= FRAME_SIZE && memcmp(received, expected, FRAME_SIZE) == 0)
			return 0;
	}
}

int main(int argc, char **argv)
{
	unsigned char expected[FRAME_SIZE] = {0};
	unsigned char frame[FRAME_SIZE] = {0};
	unsigned char reported_fake[6];
	char interface_name[IFNAME_SIZE] = {0};
	ssize_t written;
	int capture_fd;
	int device_fd;
	int i;

	if (argc != 4) {
		fprintf(stderr, "usage: %s DEVICE TRANSMIT_INTERFACE CAPTURE_INTERFACE\n", argv[0]);
		return 2;
	}
	if (strlen(argv[2]) >= sizeof(interface_name)) {
		fprintf(stderr, "interface name is too long: %s\n", argv[2]);
		return 2;
	}

	capture_fd = open_capture(argv[3]);
	if (capture_fd < 0)
		return 1;
	device_fd = open(argv[1], O_RDWR | O_CLOEXEC);
	if (device_fd < 0) {
		perror("open sheep_net device");
		close(capture_fd);
		return 1;
	}
	strcpy(interface_name, argv[2]);
	if (ioctl(device_fd, SIOCSIFLINK, interface_name) < 0) {
		perror("attach sheep_net interface");
		goto fail;
	}
	if (ioctl(device_fd, SIOCSIFADDR, fake_address) < 0) {
		perror("set sheep_net fake address");
		goto fail;
	}
	if (ioctl(device_fd, SIOCGIFADDR, reported_fake) < 0) {
		perror("read sheep_net fake address");
		goto fail;
	}
	if (memcmp(reported_fake, fake_address, sizeof(fake_address)) != 0) {
		fprintf(stderr, "sheep_net fake-address round trip changed bytes\n");
		goto fail;
	}

	memcpy(frame, peer_address, sizeof(peer_address));
	memcpy(frame + 6, fake_address, sizeof(fake_address));
	frame[12] = 0x88;
	frame[13] = 0xb5; /* IEEE 802 local experimental EtherType. */
	for (i = 14; i < FRAME_SIZE; ++i)
		frame[i] = (unsigned char)(i - 14);
	memcpy(expected, frame, sizeof(expected));
	memcpy(expected + 6, transmit_address, sizeof(transmit_address));

	written = write(device_fd, frame, sizeof(frame));
	if (written != sizeof(frame)) {
		if (written < 0)
			perror("write sheep_net frame");
		else
			fprintf(stderr, "short sheep_net write: %zd/%d\n", written, FRAME_SIZE);
		goto fail;
	}
	if (capture_expected_frame(capture_fd, expected) < 0)
		goto fail;
	if (close(device_fd) < 0) {
		perror("close sheep_net device");
		close(capture_fd);
		return 1;
	}
	close(capture_fd);

	printf("SHEEP_NET_TX_CAPTURE_OK tx=%s peer=%s bytes=%d demasqueraded=1\n",
	       interface_name, argv[3], FRAME_SIZE);
	return 0;

fail:
	close(device_fd);
	close(capture_fd);
	return 1;
}
