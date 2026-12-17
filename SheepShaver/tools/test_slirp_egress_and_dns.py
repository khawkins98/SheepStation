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

ROOT = Path(__file__).resolve().parents[2]
SLIRP_DIR = ROOT / "shared/slirp"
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

static int build_udp_dns_frame(uint8_t *out, const char *src_ip, uint16_t sport,
                               const char *dst_ip, uint16_t dport) {
    static const uint8_t dns_q[] = {
        0x12, 0x34, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x07, 'e','x','a','m','p','l','e', 0x03, 'c','o','m', 0x00,
        0x00, 0x01, 0x00, 0x01
    };
    const int udp_len = 8 + (int)sizeof(dns_q);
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
    memcpy(udp + 8, dns_q, sizeof(dns_q));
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


class SlirpEgressAndDnsTest(unittest.TestCase):
    def test_slirp_egress_loopback_and_dns_reread(self):
        with tempfile.TemporaryDirectory() as tmp:
            td = Path(tmp)
            (td / "config.h").write_text(CONFIG_H, encoding="utf-8")
            (td / "printer.h").write_text(PRINTER_H, encoding="utf-8")
            (td / "harness.c").write_text(TEST_HARNESS_C, encoding="utf-8")

            cc = os.environ.get("CC", "cc")
            objs = []
            base_flags = [
                "-std=gnu99", "-fno-strict-aliasing", "-O2", "-w",
                "-I" + str(td), "-I" + str(SLIRP_DIR),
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
            subprocess.run([cc, *objs, str(hobj), "-o", str(exe)], check=True, timeout=120)
            resolv = td / "resolv.conf"
            proc = subprocess.run([str(exe), str(resolv)], capture_output=True, text=True, timeout=30)
            if proc.returncode != 0:
                self.fail(f"test_slirp failed (rc={proc.returncode}):\n{proc.stdout}\n{proc.stderr}")


if __name__ == "__main__":
    unittest.main()
