#!/usr/bin/env python3
"""Red/regression test for shared/slirp:
  1. tcp_template() in TCPS_LISTEN (invariablyafk 143db2951b): connecting to a
     blackholed port must never emit protocol-0 / 0.0.0.0 segments while
     connect() is pending or when TCPT_KEEP expires.
  2. Rate-limited host DNS re-read (Benjamin Herrenschmidt, Snow acb229d380):
     CTL_DNS forwarding (UDP, TCP, ICMP) refreshes dns_addr from resolv.conf
     at most once per refresh interval and retains the last good server if
     resolv.conf is temporarily empty.
  3. Decision #4 slirp loopback mapping: 10.0.2.x (non-DNS) maps to 127.0.0.1.
"""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
SLIRP_DIR = ROOT / "SheepShaver/src/slirp"
SLIRP_SRCS = [
    "bootp.c", "cksum.c", "debug.c", "if.c", "ip_icmp.c", "ip_input.c",
    "ip_output.c", "mbuf.c", "misc.c", "sbuf.c", "slirp.c", "socket.c",
    "tcp_input.c", "tcp_output.c", "tcp_subr.c", "tcp_timer.c", "tftp.c", "udp.c",
]

CONFIG_H = r"""#ifndef TEST_SLIRP_CONFIG_H
#define TEST_SLIRP_CONFIG_H
#define HAVE_INET_ATON 1
#define HAVE_STDINT_H 1
#define HAVE_UNISTD_H 1
#define HAVE_STDLIB_H 1
#define HAVE_STRING_H 1
#define HAVE_STRINGS_H 1
#define HAVE_STDIO_H 1
#define HAVE_SYS_TYPES_H 1
#define HAVE_SYS_SOCKET_H 1
#define HAVE_NETINET_IN_H 1
#define HAVE_ARPA_INET_H 1
#define HAVE_SYS_SELECT_H 1
#define HAVE_SYS_IOCTL_H 1
#define HAVE_SYS_STAT_H 1
#define HAVE_SYS_TIME_H 1
#define HAVE_FCNTL_H 1
#define HAVE_STRERROR 1
#define SIZEOF_VOID_P 8
#define SIZEOF_INT 4
#define SIZEOF_LONG 8
#define SIZEOF_SHORT 2
#endif
"""

PRINTER_H = r"""#ifndef TEST_PRINTER_H
#define TEST_PRINTER_H
#include <stdint.h>
#include <sys/socket.h>
#include <unistd.h>
#define HOST_SERVICE_ATTACH_REFUSED (-2)
extern int g_printer_intercepts;
static inline int host_service_attach(uint32_t faddr, uint16_t fport,
                                      uint32_t special_addr, unsigned alias_lastbyte) {
    if (faddr == htonl(ntohl(special_addr) | alias_lastbyte) && ntohs(fport) == 515) {
        int sv[2];
        if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0) {
            close(sv[1]);
            ++g_printer_intercepts;
            return sv[0];
        }
    }
    return -1;
}
#endif
"""

TEST_HARNESS_C = r"""
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "slirp.h"

/* Hooked symbols in slirp */
static char g_resolv_path[512];
static int g_resolv_fopen_count = 0;

FILE *test_fopen(const char *path, const char *mode) {
    if (path && strcmp(path, "/etc/resolv.conf") == 0) {
        ++g_resolv_fopen_count;
        return fopen(g_resolv_path, mode);
    }
    return fopen(path, mode);
}

static struct in_addr g_last_connect_addr;
static uint16_t g_last_connect_port = 0;
static int g_connect_calls = 0;
static int g_blackhole_port = 80;
int g_printer_intercepts = 0;

int test_connect(int sockfd, const struct sockaddr *addr, socklen_t addrlen) {
    (void)sockfd;
    (void)addrlen;
    if (addr && addr->sa_family == AF_INET) {
        const struct sockaddr_in *sin = (const struct sockaddr_in *)addr;
        g_last_connect_addr = sin->sin_addr;
        g_last_connect_port = ntohs(sin->sin_port);
        ++g_connect_calls;
        if (g_last_connect_port == g_blackhole_port) {
            errno = EINPROGRESS;
            return -1;
        }
    }
    errno = EINPROGRESS;
    return -1;
}

static struct in_addr g_last_sendto_addr;
static uint16_t g_last_sendto_port = 0;
static int g_sendto_calls = 0;

ssize_t test_sendto(int sockfd, const void *buf, size_t len, int flags,
                    const struct sockaddr *dest_addr, socklen_t addrlen) {
    (void)sockfd; (void)buf; (void)flags; (void)addrlen;
    if (dest_addr && dest_addr->sa_family == AF_INET) {
        const struct sockaddr_in *sin = (const struct sockaddr_in *)dest_addr;
        g_last_sendto_addr = sin->sin_addr;
        g_last_sendto_port = ntohs(sin->sin_port);
        ++g_sendto_calls;
    }
    return (ssize_t)len;
}

const char *PrefsFindStringC(const char *name, int index) {
    (void)name; (void)index;
    return NULL;
}

/* Captured frames emitted by slirp_output */
#define MAX_FRAMES 64
#define MAX_FRAME_LEN 1600
static uint8_t g_frames[MAX_FRAMES][MAX_FRAME_LEN];
static int g_frame_lens[MAX_FRAMES];
static int g_frame_count = 0;

int slirp_can_output(void) { return 1; }

void slirp_output(const uint8_t *pkt, int pkt_len) {
    if (g_frame_count < MAX_FRAMES && pkt_len <= MAX_FRAME_LEN) {
        memcpy(g_frames[g_frame_count], pkt, (size_t)pkt_len);
        g_frame_lens[g_frame_count] = pkt_len;
        ++g_frame_count;
    }
}

static uint16_t inet_cksum(const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    uint32_t sum = 0;
    while (len > 1) {
        sum += ((uint32_t)p[0] << 8) | p[1];
        p += 2;
        len -= 2;
    }
    if (len == 1) sum += (uint32_t)p[0] << 8;
    while (sum >> 16) sum = (sum & 0xffff) + (sum >> 16);
    return (uint16_t)(~sum & 0xffff);
}

static int build_tcp_syn_frame(uint8_t *out, const char *src_ip, uint16_t sport,
                               const char *dst_ip, uint16_t dport) {
    memset(out, 0, 54);
    /* Ethernet header (14 bytes) */
    out[0] = 0x52; out[1] = 0x54; out[2] = 0x00; out[3] = 0x12; out[4] = 0x35; out[5] = 0x02;
    out[6] = 0x02; out[7] = 0x00; out[8] = 0x00; out[9] = 0x00; out[10] = 0x00; out[11] = 0x01;
    out[12] = 0x08; out[13] = 0x00; /* ETH_P_IP */

    uint8_t *ip = out + 14;
    ip[0] = 0x45; /* v4, ihl=5 */
    ip[2] = 0x00; ip[3] = 40; /* tot_len = 40 */
    ip[4] = 0x00; ip[5] = 0x01;
    ip[8] = 64; /* ttl */
    ip[9] = IPPROTO_TCP;
    struct in_addr s, d;
    inet_aton(src_ip, &s);
    inet_aton(dst_ip, &d);
    memcpy(ip + 12, &s.s_addr, 4);
    memcpy(ip + 16, &d.s_addr, 4);
    uint16_t ipcs = htons(inet_cksum(ip, 20));
    memcpy(ip + 10, &ipcs, 2);

    uint8_t *tcp = ip + 20;
    uint16_t sp = htons(sport), dp = htons(dport);
    memcpy(tcp + 0, &sp, 2);
    memcpy(tcp + 2, &dp, 2);
    tcp[7] = 1; /* seq = 1 */
    tcp[12] = 0x50; /* doff = 5 */
    tcp[13] = TH_SYN;
    tcp[14] = 0x20; tcp[15] = 0x00; /* win = 8192 */

    /* TCP pseudo-header + header checksum */
    uint8_t pseudo[32];
    memcpy(pseudo + 0, &s.s_addr, 4);
    memcpy(pseudo + 4, &d.s_addr, 4);
    pseudo[8] = 0;
    pseudo[9] = IPPROTO_TCP;
    pseudo[10] = 0; pseudo[11] = 20;
    memcpy(pseudo + 12, tcp, 20);
    uint16_t tcs = htons(inet_cksum(pseudo, 32));
    memcpy(tcp + 16, &tcs, 2);
    return 54;
}

static int build_udp_frame(uint8_t *out, const char *src_ip, uint16_t sport,
                           const char *dst_ip, uint16_t dport,
                           const uint8_t *payload, size_t payload_len) {
    const int udp_len = 8 + (int)payload_len;
    const int ip_len = 20 + udp_len;
    memset(out, 0, (size_t)(14 + ip_len));
    out[12] = 0x08; out[13] = 0x00;
    uint8_t *ip = out + 14;
    ip[0] = 0x45;
    ip[2] = (uint8_t)(ip_len >> 8); ip[3] = (uint8_t)ip_len;
    ip[8] = 64;
    ip[9] = IPPROTO_UDP;
    struct in_addr s, d;
    inet_aton(src_ip, &s);
    inet_aton(dst_ip, &d);
    memcpy(ip + 12, &s.s_addr, 4);
    memcpy(ip + 16, &d.s_addr, 4);
    uint16_t ipcs = htons(inet_cksum(ip, 20));
    memcpy(ip + 10, &ipcs, 2);

    uint8_t *udp = ip + 20;
    uint16_t sp = htons(sport), dp = htons(dport), ul = htons((uint16_t)udp_len);
    memcpy(udp + 0, &sp, 2);
    memcpy(udp + 2, &dp, 2);
    memcpy(udp + 4, &ul, 2);
    if (payload_len)
        memcpy(udp + 8, payload, payload_len);
    return 14 + ip_len;
}

static int build_udp_dns_frame(uint8_t *out, const char *src_ip, uint16_t sport,
                               const char *dst_ip, uint16_t dport) {
    static const uint8_t dns_q[] = {
        0x12, 0x34, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x07, 'e','x','a','m','p','l','e', 0x03, 'c','o','m', 0x00,
        0x00, 0x01, 0x00, 0x01
    };
    return build_udp_frame(out, src_ip, sport, dst_ip, dport, dns_q, sizeof(dns_q));
}

static int build_icmp_echo_frame(uint8_t *out, const char *src_ip, const char *dst_ip,
                                 uint16_t id, uint16_t seq) {
    const int icmp_len = 8 + 8;
    const int ip_len = 20 + icmp_len;
    memset(out, 0, (size_t)(14 + ip_len));
    out[12] = 0x08; out[13] = 0x00;
    uint8_t *ip = out + 14;
    ip[0] = 0x45;
    ip[2] = (uint8_t)(ip_len >> 8); ip[3] = (uint8_t)ip_len;
    ip[8] = 64;
    ip[9] = IPPROTO_ICMP;
    struct in_addr s, d;
    inet_aton(src_ip, &s);
    inet_aton(dst_ip, &d);
    memcpy(ip + 12, &s.s_addr, 4);
    memcpy(ip + 16, &d.s_addr, 4);
    uint16_t ipcs = htons(inet_cksum(ip, 20));
    memcpy(ip + 10, &ipcs, 2);

    uint8_t *icmp = ip + 20;
    icmp[0] = 8; /* ICMP_ECHO */
    icmp[1] = 0;
    uint16_t bid = htons(id), bseq = htons(seq);
    memcpy(icmp + 4, &bid, 2);
    memcpy(icmp + 6, &bseq, 2);
    memcpy(icmp + 8, "pingtest", 8);
    uint16_t ics = htons(inet_cksum(icmp, (size_t)icmp_len));
    memcpy(icmp + 2, &ics, 2);
    return 14 + ip_len;
}

static void write_resolv(const char *content) {
    FILE *f = fopen(g_resolv_path, "w");
    if (!f) { perror("fopen"); exit(2); }
    fputs(content, f);
    fclose(f);
}

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    snprintf(g_resolv_path, sizeof(g_resolv_path), "%s", argv[1]);
    write_resolv("nameserver 192.0.2.10\n");

    if (slirp_init() < 0) {
        fprintf(stderr, "slirp_init failed\n");
        return 2;
    }

    int fail = 0;
    int i;

    /* 1. Blackholed port egress test (TCPS_LISTEN tcp_template fix) */
    g_frame_count = 0;
    uint8_t pkt[256];
    int n = build_tcp_syn_frame(pkt, "10.0.2.15", 12345, "192.0.2.99", 80);
    slirp_input(pkt, n);
    /* Advance slowtimo until TCPT_KEEP expires (TCPTV_KEEP_INIT = 75*2 = 150) */
    for (i = 0; i < 160; ++i) tcp_slowtimo();
    printf("egress_frames=%d\n", g_frame_count);
    if (g_frame_count < 1) {
        fprintf(stderr, "FAIL egress: expected RST segment on blackholed port timeout\n");
        ++fail;
    }
    for (i = 0; i < g_frame_count; ++i) {
        if (g_frame_lens[i] < 14 + 20) continue;
        const uint8_t *ip = g_frames[i] + 14;
        uint8_t proto = ip[9];
        struct in_addr src, dst;
        memcpy(&src, ip + 12, 4);
        memcpy(&dst, ip + 16, 4);
        char sbuf[32], dbuf[32];
        snprintf(sbuf, sizeof(sbuf), "%s", inet_ntoa(src));
        snprintf(dbuf, sizeof(dbuf), "%s", inet_ntoa(dst));
        printf("egress_frame[%d]: proto=%u src=%s dst=%s\n", i, (unsigned)proto, sbuf, dbuf);
        if (proto != IPPROTO_TCP || src.s_addr == 0 || dst.s_addr == 0) {
            fprintf(stderr, "FAIL egress: invalid header proto=%u src=%s dst=%s\n",
                    (unsigned)proto, sbuf, dbuf);
            ++fail;
        }
    }

    /* 2. Host-loopback policy: 10.0.2.x (other than CTL_DNS and intercepted
     *    services like :515) is refused with RST (ECONNREFUSED) by default,
     *    and connects to 127.0.0.1 only when NS_SLIRP_ALLOW_HOST_LOOPBACK=1. */
    unsetenv("NS_SLIRP_ALLOW_HOST_LOOPBACK");
    g_connect_calls = 0;
    g_frame_count = 0;
    n = build_tcp_syn_frame(pkt, "10.0.2.15", 12346, "10.0.2.2", 8080);
    slirp_input(pkt, n);
    if (g_connect_calls != 0 || g_frame_count < 1) {
        fprintf(stderr, "FAIL loopback_default_refused: 10.0.2.2:8080 calls=%d frames=%d\n",
                g_connect_calls, g_frame_count);
        ++fail;
    } else {
        const uint8_t *tcp = g_frames[0] + 14 + 20;
        if ((tcp[13] & TH_RST) == 0) {
            fprintf(stderr, "FAIL loopback_default_refused: expected TH_RST, got flags=0x%02x\n", tcp[13]);
            ++fail;
        }
    }
    g_connect_calls = 0;
    g_frame_count = 0;
    n = build_tcp_syn_frame(pkt, "10.0.2.15", 12347, "10.0.2.99", 8080);
    slirp_input(pkt, n);
    if (g_connect_calls != 0 || g_frame_count < 1) {
        fprintf(stderr, "FAIL loopback_default_refused: 10.0.2.99:8080 calls=%d frames=%d\n",
                g_connect_calls, g_frame_count);
        ++fail;
    }

    /* Non-DNS port on 10.0.2.3 (CTL_DNS) must also be refused by default */
    g_connect_calls = 0;
    g_frame_count = 0;
    n = build_tcp_syn_frame(pkt, "10.0.2.15", 12349, "10.0.2.3", 8080);
    slirp_input(pkt, n);
    if (g_connect_calls != 0 || g_frame_count < 1) {
        fprintf(stderr, "FAIL dns_non53_refused: 10.0.2.3:8080 calls=%d frames=%d\n",
                g_connect_calls, g_frame_count);
        ++fail;
    }

    /* Direct host loopback (127.0.0.0/8) and unspecified (0.0.0.0/8) must be refused by default */
    g_connect_calls = 0;
    g_frame_count = 0;
    n = build_tcp_syn_frame(pkt, "10.0.2.15", 12352, "127.0.0.1", 8080);
    slirp_input(pkt, n);
    if (g_connect_calls != 0 || g_frame_count < 1) {
        fprintf(stderr, "FAIL direct_loopback_8080_refused: calls=%d frames=%d\n",
                g_connect_calls, g_frame_count);
        ++fail;
    }
    g_connect_calls = 0;
    g_frame_count = 0;
    n = build_tcp_syn_frame(pkt, "10.0.2.15", 12353, "127.0.0.1", 443);
    slirp_input(pkt, n);
    if (g_connect_calls != 0 || g_frame_count < 1) {
        fprintf(stderr, "FAIL direct_loopback_443_refused: calls=%d frames=%d\n",
                g_connect_calls, g_frame_count);
        ++fail;
    }
    g_connect_calls = 0;
    g_frame_count = 0;
    n = build_tcp_syn_frame(pkt, "10.0.2.15", 12354, "0.0.0.0", 8080);
    slirp_input(pkt, n);
    if (g_connect_calls != 0 || g_frame_count < 1) {
        fprintf(stderr, "FAIL unspecified_0_refused: calls=%d frames=%d\n",
                g_connect_calls, g_frame_count);
        ++fail;
    }

    /* Printer port 515 intercepts before loopback refusal */
    g_connect_calls = 0;
    g_printer_intercepts = 0;
    n = build_tcp_syn_frame(pkt, "10.0.2.15", 12350, "10.0.2.2", 515);
    slirp_input(pkt, n);
    if (g_connect_calls != 0 || g_printer_intercepts != 1) {
        fprintf(stderr, "FAIL printer_intercept: calls=%d intercepts=%d\n",
                g_connect_calls, g_printer_intercepts);
        ++fail;
    }

    /* Explicit opt-in NS_SLIRP_ALLOW_HOST_LOOPBACK=1 restores 127.0.0.1 and alias connect */
    setenv("NS_SLIRP_ALLOW_HOST_LOOPBACK", "1", 1);
    g_connect_calls = 0;
    n = build_tcp_syn_frame(pkt, "10.0.2.15", 12351, "10.0.2.2", 8080);
    slirp_input(pkt, n);
    if (g_connect_calls < 1 || strcmp(inet_ntoa(g_last_connect_addr), "127.0.0.1") != 0) {
        fprintf(stderr, "FAIL loopback_opt_in: 10.0.2.2 connected to %s (expected 127.0.0.1)\n",
                inet_ntoa(g_last_connect_addr));
        ++fail;
    }
    g_connect_calls = 0;
    n = build_tcp_syn_frame(pkt, "10.0.2.15", 12355, "127.0.0.1", 8080);
    slirp_input(pkt, n);
    if (g_connect_calls < 1 || strcmp(inet_ntoa(g_last_connect_addr), "127.0.0.1") != 0) {
        fprintf(stderr, "FAIL direct_loopback_opt_in: 127.0.0.1:8080 calls=%d addr=%s\n",
                g_connect_calls, inet_ntoa(g_last_connect_addr));
        ++fail;
    }
    g_connect_calls = 0;
    n = build_tcp_syn_frame(pkt, "10.0.2.15", 12356, "127.0.0.1", 443);
    slirp_input(pkt, n);
    if (g_connect_calls < 1 || strcmp(inet_ntoa(g_last_connect_addr), "127.0.0.1") != 0) {
        fprintf(stderr, "FAIL direct_loopback_443_opt_in: 127.0.0.1:443 calls=%d addr=%s\n",
                g_connect_calls, inet_ntoa(g_last_connect_addr));
        ++fail;
    }
    g_connect_calls = 0;
    n = build_tcp_syn_frame(pkt, "10.0.2.15", 12357, "0.0.0.0", 8080);
    slirp_input(pkt, n);
    if (g_connect_calls < 1 || strcmp(inet_ntoa(g_last_connect_addr), "0.0.0.0") != 0) {
        fprintf(stderr, "FAIL unspecified_opt_in: 0.0.0.0:8080 calls=%d addr=%s\n",
                g_connect_calls, inet_ntoa(g_last_connect_addr));
        ++fail;
    }
    unsetenv("NS_SLIRP_ALLOW_HOST_LOOPBACK");

    /* 2b. UDP and ICMP loopback / alias SSRF policy */
    {
        static const uint8_t udp_payload[4] = {'t','e','s','t'};
        const char *blocked_udp_ips[] = {"127.0.0.1", "0.0.0.0", "10.0.2.2", "10.0.2.3", "10.0.2.99"};
        uint16_t blocked_udp_ports[] = {8080, 8080, 8080, 8080, 53};
        uint16_t usport = 41000;
        unsetenv("NS_SLIRP_ALLOW_HOST_LOOPBACK");
        for (int k = 0; k < 5; ++k) {
            g_sendto_calls = 0;
            g_frame_count = 0;
            n = build_udp_frame(pkt, "10.0.2.15", usport++,
                                blocked_udp_ips[k], blocked_udp_ports[k],
                                udp_payload, sizeof(udp_payload));
            slirp_input(pkt, n);
            if (g_sendto_calls != 0 || g_frame_count < 1 ||
                (g_frames[0][14 + 9] != IPPROTO_ICMP)) {
                fprintf(stderr, "FAIL udp_blocked %s:%u sendto=%d frames=%d\n",
                        blocked_udp_ips[k], blocked_udp_ports[k],
                        g_sendto_calls, g_frame_count);
                ++fail;
            }
        }

        /* ICMP ECHO to alias_addr (10.0.2.2) still replies synthetically without sendto */
        g_sendto_calls = 0;
        g_frame_count = 0;
        n = build_icmp_echo_frame(pkt, "10.0.2.15", "10.0.2.2", 1, 1);
        slirp_input(pkt, n);
        if (g_sendto_calls != 0 || g_frame_count != 1 ||
            g_frames[0][14 + 9] != IPPROTO_ICMP || g_frames[0][14 + 20] != 0 /* ICMP_ECHOREPLY */) {
            fprintf(stderr, "FAIL icmp_alias_echo: sendto=%d frames=%d\n",
                    g_sendto_calls, g_frame_count);
            ++fail;
        }

        /* ICMP ECHO to 127.0.0.1, 0.0.0.0, 10.0.2.99, 10.0.2.3 must be refused by default */
        const char *blocked_icmp_ips[] = {"127.0.0.1", "0.0.0.0", "10.0.2.99", "10.0.2.3"};
        for (int k = 0; k < 4; ++k) {
            g_sendto_calls = 0;
            g_frame_count = 0;
            n = build_icmp_echo_frame(pkt, "10.0.2.15", blocked_icmp_ips[k], 2, (uint16_t)(k + 1));
            slirp_input(pkt, n);
            if (g_sendto_calls != 0 || g_frame_count < 1 ||
                g_frames[0][14 + 9] != IPPROTO_ICMP ||
                g_frames[0][14 + 20] != 3 /* ICMP_UNREACH */) {
                fprintf(stderr, "FAIL icmp_blocked %s: sendto=%d frames=%d\n",
                        blocked_icmp_ips[k], g_sendto_calls, g_frame_count);
                ++fail;
            }
        }

        /* External ICMP ECHO is allowed by default */
        g_sendto_calls = 0;
        n = build_icmp_echo_frame(pkt, "10.0.2.15", "192.0.2.99", 3, 1);
        slirp_input(pkt, n);
        if (g_sendto_calls != 1 || strcmp(inet_ntoa(g_last_sendto_addr), "192.0.2.99") != 0) {
            fprintf(stderr, "FAIL icmp_external: sendto=%d addr=%s\n",
                    g_sendto_calls, inet_ntoa(g_last_sendto_addr));
            ++fail;
        }

        /* Opt-in NS_SLIRP_ALLOW_HOST_LOOPBACK=1 restores UDP and ICMP loopback/alias */
        setenv("NS_SLIRP_ALLOW_HOST_LOOPBACK", "1", 1);
        g_sendto_calls = 0;
        n = build_udp_frame(pkt, "10.0.2.15", usport++, "127.0.0.1", 8080,
                            udp_payload, sizeof(udp_payload));
        slirp_input(pkt, n);
        if (g_sendto_calls != 1 || strcmp(inet_ntoa(g_last_sendto_addr), "127.0.0.1") != 0) {
            fprintf(stderr, "FAIL udp_opt_in_127: sendto=%d addr=%s\n",
                    g_sendto_calls, inet_ntoa(g_last_sendto_addr));
            ++fail;
        }
        g_sendto_calls = 0;
        n = build_udp_frame(pkt, "10.0.2.15", usport++, "0.0.0.0", 8080,
                            udp_payload, sizeof(udp_payload));
        slirp_input(pkt, n);
        if (g_sendto_calls != 1 || strcmp(inet_ntoa(g_last_sendto_addr), "0.0.0.0") != 0) {
            fprintf(stderr, "FAIL udp_opt_in_0: sendto=%d addr=%s\n",
                    g_sendto_calls, inet_ntoa(g_last_sendto_addr));
            ++fail;
        }
        g_sendto_calls = 0;
        n = build_udp_frame(pkt, "10.0.2.15", usport++, "10.0.2.2", 8080,
                            udp_payload, sizeof(udp_payload));
        slirp_input(pkt, n);
        if (g_sendto_calls != 1 || strcmp(inet_ntoa(g_last_sendto_addr), "127.0.0.1") != 0) {
            fprintf(stderr, "FAIL udp_opt_in_alias: sendto=%d addr=%s\n",
                    g_sendto_calls, inet_ntoa(g_last_sendto_addr));
            ++fail;
        }
        g_sendto_calls = 0;
        n = build_icmp_echo_frame(pkt, "10.0.2.15", "127.0.0.1", 4, 1);
        slirp_input(pkt, n);
        if (g_sendto_calls != 1 || strcmp(inet_ntoa(g_last_sendto_addr), "127.0.0.1") != 0) {
            fprintf(stderr, "FAIL icmp_opt_in_127: sendto=%d addr=%s\n",
                    g_sendto_calls, inet_ntoa(g_last_sendto_addr));
            ++fail;
        }
        g_sendto_calls = 0;
        n = build_icmp_echo_frame(pkt, "10.0.2.15", "0.0.0.0", 4, 2);
        slirp_input(pkt, n);
        if (g_sendto_calls != 1 || strcmp(inet_ntoa(g_last_sendto_addr), "0.0.0.0") != 0) {
            fprintf(stderr, "FAIL icmp_opt_in_0: sendto=%d addr=%s\n",
                    g_sendto_calls, inet_ntoa(g_last_sendto_addr));
            ++fail;
        }
        unsetenv("NS_SLIRP_ALLOW_HOST_LOOPBACK");
    }

    /* 3. Rate-limited host DNS re-read (UDP + TCP + resilience) */
    g_resolv_fopen_count = 0;
    g_sendto_calls = 0;
    uint16_t sport = 40000;
    n = build_udp_dns_frame(pkt, "10.0.2.15", sport++, "10.0.2.3", 53);
    slirp_input(pkt, n);
    if (g_sendto_calls < 1 || strcmp(inet_ntoa(g_last_sendto_addr), "192.0.2.10") != 0) {
        fprintf(stderr, "FAIL dns_init: got %s\n", inet_ntoa(g_last_sendto_addr));
        ++fail;
    }

    /* Update resolv.conf; within 10s rate-limit window, must NOT re-read */
    write_resolv("nameserver 198.51.100.20\n");
    curtime += 5000;
    int fopen_before = g_resolv_fopen_count;
    n = build_udp_dns_frame(pkt, "10.0.2.15", sport++, "10.0.2.3", 53);
    slirp_input(pkt, n);
    if (g_resolv_fopen_count != fopen_before ||
        strcmp(inet_ntoa(g_last_sendto_addr), "192.0.2.10") != 0) {
        fprintf(stderr, "FAIL dns_ratelimit: fopen=%d->%d addr=%s\n",
                fopen_before, g_resolv_fopen_count, inet_ntoa(g_last_sendto_addr));
        ++fail;
    }

    /* Advance past 10s window: MUST re-read and adopt 198.51.100.20 */
    curtime += 6000;
    fopen_before = g_resolv_fopen_count;
    n = build_udp_dns_frame(pkt, "10.0.2.15", sport++, "10.0.2.3", 53);
    slirp_input(pkt, n);
    printf("dns_refresh: fopen=%d->%d addr=%s\n",
           fopen_before, g_resolv_fopen_count, inet_ntoa(g_last_sendto_addr));
    if (g_resolv_fopen_count <= fopen_before ||
        strcmp(inet_ntoa(g_last_sendto_addr), "198.51.100.20") != 0) {
        fprintf(stderr, "FAIL dns_refresh: expected 198.51.100.20, got %s (fopen=%d->%d)\n",
                inet_ntoa(g_last_sendto_addr), fopen_before, g_resolv_fopen_count);
        ++fail;
    }

    /* TCP CTL_DNS path also sees refreshed DNS server */
    write_resolv("nameserver 203.0.113.30\n");
    curtime += 11000;
    g_connect_calls = 0;
    n = build_tcp_syn_frame(pkt, "10.0.2.15", 12348, "10.0.2.3", 53);
    slirp_input(pkt, n);
    if (g_connect_calls < 1 || strcmp(inet_ntoa(g_last_connect_addr), "203.0.113.30") != 0) {
        fprintf(stderr, "FAIL dns_tcp: expected 203.0.113.30, got %s\n",
                inet_ntoa(g_last_connect_addr));
        ++fail;
    }

    /* Empty resolv.conf during transient network switch keeps last good DNS */
    write_resolv("");
    curtime += 11000;
    n = build_udp_dns_frame(pkt, "10.0.2.15", sport++, "10.0.2.3", 53);
    slirp_input(pkt, n);
    if (strcmp(inet_ntoa(g_last_sendto_addr), "203.0.113.30") != 0) {
        fprintf(stderr, "FAIL dns_empty_fallback: expected 203.0.113.30, got %s\n",
                inet_ntoa(g_last_sendto_addr));
        ++fail;
    }

    if (fail) return 1;
    printf("test_slirp_egress_and_dns_bin: PASS\n");
    return 0;
}
"""


TCP_EMU_HARNESS_C = r"""
#include <arpa/inet.h>
#include <assert.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "slirp.h"

int g_printer_intercepts = 0;
FILE *test_fopen(const char *path, const char *mode) { return fopen(path, mode); }
int test_connect(int sockfd, const struct sockaddr *addr, socklen_t addrlen) {
    (void)sockfd; (void)addr; (void)addrlen;
    errno = EINPROGRESS;
    return -1;
}
ssize_t test_sendto(int sockfd, const void *buf, size_t len, int flags,
                    const struct sockaddr *dest_addr, socklen_t addrlen) {
    (void)sockfd; (void)buf; (void)flags; (void)dest_addr; (void)addrlen;
    return (ssize_t)len;
}
const char *PrefsFindStringC(const char *name, int index) {
    (void)name; (void)index;
    return NULL;
}
int slirp_can_output(void) { return 1; }
void slirp_output(const uint8_t *pkt, int pkt_len) { (void)pkt; (void)pkt_len; }

static uint16_t inet_cksum(const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    uint32_t sum = 0;
    while (len > 1) {
        sum += ((uint32_t)p[0] << 8) | p[1];
        p += 2;
        len -= 2;
    }
    if (len == 1) sum += (uint32_t)p[0] << 8;
    while (sum >> 16) sum = (sum & 0xffff) + (sum >> 16);
    return (uint16_t)(~sum & 0xffff);
}

static int build_tcp_frame(uint8_t *out, const char *src_ip, uint16_t sport,
                           const char *dst_ip, uint16_t dport,
                           uint32_t seq, uint32_t ack, uint8_t flags,
                           const uint8_t *payload, size_t plen) {
    const int ip_len = 40 + (int)plen;
    memset(out, 0, (size_t)(14 + ip_len));
    out[0] = 0x52; out[1] = 0x54; out[2] = 0x00; out[3] = 0x12; out[4] = 0x35; out[5] = 0x02;
    out[6] = 0x02; out[7] = 0x00; out[8] = 0x00; out[9] = 0x00; out[10] = 0x00; out[11] = 0x01;
    out[12] = 0x08; out[13] = 0x00;

    uint8_t *ip = out + 14;
    ip[0] = 0x45;
    ip[2] = (uint8_t)(ip_len >> 8); ip[3] = (uint8_t)ip_len;
    ip[4] = 0x00; ip[5] = 0x01;
    ip[8] = 64;
    ip[9] = IPPROTO_TCP;
    struct in_addr s, d;
    inet_aton(src_ip, &s);
    inet_aton(dst_ip, &d);
    memcpy(ip + 12, &s.s_addr, 4);
    memcpy(ip + 16, &d.s_addr, 4);
    uint16_t ipcs = htons(inet_cksum(ip, 20));
    memcpy(ip + 10, &ipcs, 2);

    uint8_t *tcp = ip + 20;
    uint16_t sp = htons(sport), dp = htons(dport);
    uint32_t bseq = htonl(seq), back = htonl(ack);
    memcpy(tcp + 0, &sp, 2);
    memcpy(tcp + 2, &dp, 2);
    memcpy(tcp + 4, &bseq, 4);
    memcpy(tcp + 8, &back, 4);
    tcp[12] = 0x50;
    tcp[13] = flags;
    tcp[14] = 0x20; tcp[15] = 0x00;
    if (plen)
        memcpy(tcp + 20, payload, plen);

    uint8_t pseudo[12 + 20 + 1500];
    memcpy(pseudo + 0, &s.s_addr, 4);
    memcpy(pseudo + 4, &d.s_addr, 4);
    pseudo[8] = 0;
    pseudo[9] = IPPROTO_TCP;
    uint16_t tcplen = htons((uint16_t)(20 + plen));
    memcpy(pseudo + 10, &tcplen, 2);
    memcpy(pseudo + 12, tcp, 20 + plen);
    uint16_t tcs = htons(inet_cksum(pseudo, 12 + 20 + plen));
    memcpy(tcp + 16, &tcs, 2);
    return 14 + ip_len;
}

static void feed_slirp_tcp_payloads(uint16_t dport, uint16_t sport,
                                    const uint8_t *payload, size_t plen, int segs) {
    uint8_t pkt[1600];
    int n = build_tcp_frame(pkt, "10.0.2.15", sport, "192.0.2.50", dport,
                            1000u, 0u, TH_SYN, NULL, 0);
    slirp_input(pkt, n);
    /* Locate the created socket and advance to TCPS_ESTABLISHED to deliver segments. */
    struct socket *so;
    for (so = tcb.so_next; so != &tcb; so = so->so_next) {
        if (so->so_lport == htons(sport) && so->so_fport == htons(dport)) {
            struct tcpcb *tp = sototcpcb(so);
            assert(so->so_emu == 0);
            tp->t_state = TCPS_ESTABLISHED;
            tp->rcv_nxt = 1001u;
            tp->snd_nxt = 1u;
            tp->snd_una = 1u;
            break;
        }
    }
    assert(so != &tcb);
    uint32_t seq = 1001u;
    for (int i = 0; i < segs; ++i) {
        n = build_tcp_frame(pkt, "10.0.2.15", sport, "192.0.2.50", dport,
                            seq, 1u, TH_ACK, payload, plen);
        slirp_input(pkt, n);
        seq += (uint32_t)plen;
    }
}

static struct mbuf *make_exact_mbuf(const uint8_t *data, size_t len) {
    struct mbuf *m = m_get();
    assert(m != NULL);
    /* Place data right at the end of m_dat/m_ext so M_FREEROOM(m) == 0 to catch OOB m->m_data[m->m_len] = 0! */
    if ((int)len > m->m_size)
        m_inc(m, (int)len);
    char *base = (m->m_flags & M_EXT) ? m->m_ext : m->m_dat;
    m->m_data = base + m->m_size - len;
    m->m_len = (int)len;
    if (len)
        memcpy(m->m_data, data, len);
    return m;
}

int main(void) {
    if (slirp_init() < 0)
        return 2;

    struct socket *listeners[] = {solisten(0, 0, 0, 0), udp_listen(0, 0, 0, 0)};
    for (int i = 0; i < 2; ++i) {
        struct sockaddr_in bound;
        socklen_t len = sizeof(bound);
        assert(listeners[i]);
        assert(getsockname(listeners[i]->s, (struct sockaddr *)&bound, &len) == 0);
        assert(bound.sin_addr.s_addr == htonl(INADDR_LOOPBACK));
    }
    tcp_close(sototcpcb(listeners[0]));
    udp_detach(listeners[1]);

    struct socket udp = {0};
    udp.so_fport = htons(7648);
    udp_tos(&udp);
    assert(!udp.so_emu);
    static const uint8_t port[] = "1234";
    feed_slirp_tcp_payloads(513, 51005, port, sizeof(port), 1);
    feed_slirp_tcp_payloads(514, 51006, port, sizeof(port), 1);
    feed_slirp_tcp_payloads(544, 51007, port, sizeof(port), 1);
    for (struct socket *it = tcb.so_next; it != &tcb; it = it->so_next)
        assert(!(it->so_state & SS_FACCEPTCONN));

    /* 1. tcptos[] must leave legacy ports 113, 6667, 6668, 7070, 21 un-emulated (so_emu == 0). */
    uint8_t seg1460[1460];
    memset(seg1460, 'A', sizeof(seg1460));
    feed_slirp_tcp_payloads(113, 51001, seg1460, sizeof(seg1460), 8);

    static const uint8_t bad_irc[] = "DCC SEND x 2130706433 1234 5678";
    feed_slirp_tcp_payloads(6667, 51002, bad_irc, sizeof(bad_irc) - 1, 1);

    static const uint8_t bad_ra[] = {'P','N','A',0,5,0,2};
    feed_slirp_tcp_payloads(7070, 51003, bad_ra, sizeof(bad_ra), 1);

    static const uint8_t bad_ftp[] = "PORT 1,1,1,1,1,1\r\n";
    feed_slirp_tcp_payloads(21, 51004, bad_ftp, sizeof(bad_ftp) - 1, 1);

    /* 2. Direct tcp_emu() defensive hardening under ASan/UBSan: */
    /* 2a. EMU_IDENT with 8 x 1460-byte segments without CR/LF (previously overflowed sb_data heap). */
    struct socket *so = socreate();
    assert(so != NULL && tcp_attach(so) == 0);
    sototcpcb(so)->t_state = TCPS_ESTABLISHED;
    so->so_emu = EMU_IDENT;
    for (int i = 0; i < 8; ++i) {
        struct mbuf *m = make_exact_mbuf(seg1460, sizeof(seg1460));
        if (!so->so_emu || tcp_emu(so, m))
            m_free(m);
    }

    /* 2b. EMU_IDENT with exact-sized mbuf (M_FREEROOM == 0) + CRLF (previously wrote 1 byte OOB). */
    so->so_emu = EMU_IDENT;
    so->so_rcv.sb_cc = 0;
    so->so_rcv.sb_rptr = so->so_rcv.sb_wptr = so->so_rcv.sb_data;
    {
        static const uint8_t idq[] = "1234, 5678\r\n";
        struct mbuf *m = make_exact_mbuf(idq, sizeof(idq) - 1);
        assert(tcp_emu(so, m) == 0);
    }

    /* 2c. EMU_FTP with M_FREEROOM == 0 and expanding address (previously wrote OOB + overflowed). */
    so->so_emu = EMU_FTP;
    {
        static const uint8_t ftp_port[] = "PORT 1,1,1,1,1,1\r\ntrailing";
        struct mbuf *m = make_exact_mbuf(ftp_port, sizeof(ftp_port) - 1);
        if (tcp_emu(so, m)) m_free(m);
    }

    /* 2d. EMU_IRC with M_FREEROOM == 0 and DCC SEND without NUL (previously wrote OOB + overflowed). */
    so->so_emu = EMU_IRC;
    {
        struct mbuf *m = make_exact_mbuf(bad_irc, sizeof(bad_irc) - 1);
        if (tcp_emu(so, m)) m_free(m);
    }

    /* 2e. EMU_REALAUDIO with truncated 1-byte/2-byte PNA packets (previously OOB read/write). */
    so->so_emu = EMU_REALAUDIO;
    {
        static const uint8_t ra1[] = {'P','N','A',0,5,0}; /* ends mid-case 5 before *(bptr+1) */
        struct mbuf *m1 = make_exact_mbuf(ra1, sizeof(ra1));
        if (tcp_emu(so, m1)) m_free(m1);
        static const uint8_t ra2[] = {0x1b}; /* 1-byte packet if ra lingered */
        struct mbuf *m2 = make_exact_mbuf(ra2, sizeof(ra2));
        if (tcp_emu(so, m2)) m_free(m2);
    }

    printf("TCP_EMU_HARDENING_OK\n");
    return 0;
}
"""


class SlirpEgressAndDnsTest(unittest.TestCase):
    def _compile_and_run(self, harness_c, args, extra_flags=()):
        with tempfile.TemporaryDirectory() as tmp:
            td = Path(tmp)
            (td / "config.h").write_text(CONFIG_H, encoding="utf-8")
            (td / "printer.h").write_text(PRINTER_H, encoding="utf-8")
            (td / "harness.c").write_text(harness_c, encoding="utf-8")

            cc = os.environ.get("CC", "cc")
            objs = []
            base_flags = [
                "-std=gnu99", "-fno-strict-aliasing", "-O1", "-g", "-w",
                *extra_flags, "-I" + str(td), "-I" + str(SLIRP_DIR),
            ]
            for src in SLIRP_SRCS:
                obj = td / (src + ".o")
                extra = []
                if src == "slirp.c":
                    extra.append("-Dfopen=test_fopen")
                elif src == "tcp_subr.c":
                    extra.append("-Dconnect=test_connect")
                elif src in ("socket.c", "ip_icmp.c"):
                    extra.append("-Dsendto=test_sendto")
                subprocess.run(
                    [cc, *base_flags, *extra, "-c", str(SLIRP_DIR / src), "-o", str(obj)],
                    check=True,
                    timeout=120,
                )
                objs.append(str(obj))
            hobj = td / "harness.c.o"
            subprocess.run(
                [cc, *base_flags, "-c", str(td / "harness.c"), "-o", str(hobj)],
                check=True,
                timeout=120,
            )
            exe = td / "test_slirp"
            subprocess.run([cc, *extra_flags, *objs, str(hobj), "-o", str(exe)], check=True, timeout=120)
            resolv = td / "resolv.conf"
            run_args = [str(exe)] + [str(a).replace("{RESOLV}", str(resolv)) for a in args]
            proc = subprocess.run(run_args, capture_output=True, text=True, timeout=30)
            if proc.returncode != 0:
                self.fail(f"test_slirp failed (rc={proc.returncode}):\n{proc.stdout}\n{proc.stderr}")
            return proc.stdout

    def test_slirp_egress_loopback_and_dns_reread(self):
        self._compile_and_run(TEST_HARNESS_C, ["{RESOLV}"])

    def test_slirp_tcp_emu_asan_hardening(self):
        out = self._compile_and_run(
            TCP_EMU_HARNESS_C,
            [],
            extra_flags=("-fsanitize=address,undefined", "-fno-sanitize=alignment", "-fno-omit-frame-pointer"),
        )
        self.assertIn("TCP_EMU_HARDENING_OK", out)


if __name__ == "__main__":
    unittest.main()
