#!/usr/bin/env python3
"""ASan + UBSan regression test for shared/slirp ip_reass and m_cat/m_inc.

Covers:
  - Case A (CVE-2019-14378): ip_reass stale m_dat delta on both m_dat -> M_EXT
    and M_EXT -> realloc'd M_EXT (plus M_EXT without realloc).
  - Case B (CVE-2020-1983): m_cat heap-buffer-overflow when n->m_len exceeds
    M_FREEROOM(m) + MINCSIZE, plus m_inc equal-size and zero/non-positive n_len.
  - Case C: oversized (> 65535 total IPv4 length) and 16-bit-wrap fragment
    edge cases dropped cleanly without overflow or leaked ipq/mbufs.
"""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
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
#if defined(__BYTE_ORDER__) && defined(__ORDER_BIG_ENDIAN__) && (__BYTE_ORDER__ == __ORDER_BIG_ENDIAN__)
#define WORDS_BIGENDIAN 1
#endif
#endif
"""

PRINTER_H = r"""#ifndef TEST_PRINTER_H
#define TEST_PRINTER_H
#include <stdint.h>
#define HOST_SERVICE_ATTACH_REFUSED (-2)
static inline int host_service_attach(uint32_t faddr, uint16_t fport,
                                      uint32_t special_addr, unsigned alias_lastbyte) {
    (void)faddr; (void)fport; (void)special_addr; (void)alias_lastbyte;
    return -1;
}
#endif
"""

TEST_HARNESS_C = r"""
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
#include "libslirp.h"
#include "socket.h"
#include "udp.h"
#include "ip_icmp.h"

static char g_resolv_path[512];

FILE *test_fopen(const char *path, const char *mode) {
    if (path && strcmp(path, "/etc/resolv.conf") == 0) {
        return fopen(g_resolv_path, mode);
    }
    return fopen(path, mode);
}

static uint8_t g_last_send_buf[65536];
static size_t g_last_send_len = 0;
static int g_sendto_calls = 0;

ssize_t test_sendto(int sockfd, const void *buf, size_t len, int flags,
                    const struct sockaddr *dest_addr, socklen_t addrlen) {
    (void)sockfd;
    (void)flags;
    (void)dest_addr;
    (void)addrlen;
    if (len <= sizeof(g_last_send_buf)) {
        memcpy(g_last_send_buf, buf, len);
    }
    g_last_send_len = len;
    ++g_sendto_calls;
    return (ssize_t)len;
}

const char *PrefsFindStringC(const char *name, int index) {
    (void)name;
    (void)index;
    return NULL;
}

int slirp_can_output(void) { return 1; }

void slirp_output(const uint8_t *pkt, int pkt_len) {
    (void)pkt;
    (void)pkt_len;
}

static void drain_udb(void) {
    struct socket *so = udb.so_next;
    while (so != &udb) {
        struct socket *next = so->so_next;
        if (so->s >= 0) {
            close(so->s);
            so->s = -1;
        }
        sofree(so);
        so = next;
    }
}

static void reset_capture(void) {
    g_sendto_calls = 0;
    g_last_send_len = 0;
    memset(g_last_send_buf, 0, sizeof(g_last_send_buf));
}

static uint16_t raw_cksum(const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    uint32_t sum = 0;
    while (len > 1) {
        sum += ((uint32_t)p[0] << 8) | p[1];
        p += 2;
        len -= 2;
    }
    if (len == 1) {
        sum += ((uint32_t)p[0] << 8);
    }
    while (sum >> 16) {
        sum = (sum & 0xffffu) + (sum >> 16);
    }
    return htons((uint16_t)(~sum & 0xffffu));
}

static void fill_pattern(uint8_t *dst, size_t len, uint8_t seed) {
    for (size_t i = 0; i < len; ++i) {
        dst[i] = (uint8_t)((i * 73u + seed) & 0xffu);
    }
}

static size_t build_udp_datagram(uint8_t *out, uint16_t sport, uint16_t dport,
                                 const uint8_t *payload, size_t payload_len,
                                 uint32_t src_ip_host, uint32_t dst_ip_host) {
    size_t udp_len = 8 + payload_len;
    out[0] = (uint8_t)(sport >> 8);
    out[1] = (uint8_t)(sport & 0xff);
    out[2] = (uint8_t)(dport >> 8);
    out[3] = (uint8_t)(dport & 0xff);
    out[4] = (uint8_t)(udp_len >> 8);
    out[5] = (uint8_t)(udp_len & 0xff);
    out[6] = 0;
    out[7] = 0;
    memcpy(out + 8, payload, payload_len);

    uint32_t sum = 0;
    sum += (src_ip_host >> 16) & 0xffffu;
    sum += src_ip_host & 0xffffu;
    sum += (dst_ip_host >> 16) & 0xffffu;
    sum += dst_ip_host & 0xffffu;
    sum += IPPROTO_UDP;
    sum += (uint32_t)udp_len;
    for (size_t i = 0; i + 1 < udp_len; i += 2) {
        sum += ((uint32_t)out[i] << 8) | out[i + 1];
    }
    if (udp_len & 1) {
        sum += ((uint32_t)out[udp_len - 1] << 8);
    }
    while (sum >> 16) {
        sum = (sum & 0xffffu) + (sum >> 16);
    }
    uint16_t csum = (uint16_t)(~sum & 0xffffu);
    if (csum == 0) csum = 0xffffu;
    out[6] = (uint8_t)(csum >> 8);
    out[7] = (uint8_t)(csum & 0xff);
    return udp_len;
}

static int build_ip_packet(uint8_t *ip_buf, uint16_t ip_id, uint16_t frag_off_bytes,
                           int mf, uint8_t ip_hl_words, uint8_t proto,
                           uint32_t src_ip_host, uint32_t dst_ip_host,
                           const uint8_t *payload, size_t payload_len) {
    size_t hlen = (size_t)ip_hl_words * 4u;
    memset(ip_buf, 0, hlen);
    ip_buf[0] = (uint8_t)((4u << 4) | (ip_hl_words & 0x0fu));
    ip_buf[1] = 0;
    uint16_t tot_len = (uint16_t)(hlen + payload_len);
    ip_buf[2] = (uint8_t)(tot_len >> 8);
    ip_buf[3] = (uint8_t)(tot_len & 0xff);
    ip_buf[4] = (uint8_t)(ip_id >> 8);
    ip_buf[5] = (uint8_t)(ip_id & 0xff);
    uint16_t off_field = (uint16_t)((frag_off_bytes >> 3) | (mf ? IP_MF : 0));
    ip_buf[6] = (uint8_t)(off_field >> 8);
    ip_buf[7] = (uint8_t)(off_field & 0xff);
    ip_buf[8] = 64;
    ip_buf[9] = proto;
    uint32_t s = htonl(src_ip_host);
    uint32_t d = htonl(dst_ip_host);
    memcpy(ip_buf + 12, &s, 4);
    memcpy(ip_buf + 16, &d, 4);
    for (size_t i = 20; i < hlen; ++i) {
        ip_buf[i] = IPOPT_NOP;
    }
    uint16_t csum = raw_cksum(ip_buf, hlen);
    memcpy(ip_buf + 10, &csum, 2);
    if (payload_len > 0) {
        memcpy(ip_buf + hlen, payload, payload_len);
    }
    return (int)(hlen + payload_len);
}

static int build_eth_ip_frag(uint8_t *frame, uint16_t ip_id, uint16_t frag_off_bytes,
                             int mf, uint8_t ip_hl_words, uint8_t proto,
                             uint32_t src_ip_host, uint32_t dst_ip_host,
                             const uint8_t *payload, size_t payload_len) {
    static const uint8_t dst_mac[6] = {0x52, 0x55, 0x0a, 0x00, 0x02, 0x02};
    static const uint8_t src_mac[6] = {0x52, 0x55, 0x0a, 0x00, 0x02, 0x15};
    memcpy(frame, dst_mac, 6);
    memcpy(frame + 6, src_mac, 6);
    frame[12] = 0x08;
    frame[13] = 0x00;
    int ip_len = build_ip_packet(frame + 14, ip_id, frag_off_bytes, mf,
                                 ip_hl_words, proto, src_ip_host, dst_ip_host,
                                 payload, payload_len);
    return 14 + ip_len;
}

static void assert_clean_queues(const char *tag) {
    if (ipq.ip_link.next != &ipq.ip_link || ipq.ip_link.prev != &ipq.ip_link) {
        fprintf(stderr, "FAIL %s: ipq not empty\n", tag);
        abort();
    }
    if (m_usedlist.m_next != &m_usedlist || m_usedlist.m_prev != &m_usedlist) {
        fprintf(stderr, "FAIL %s: m_usedlist not empty\n", tag);
        abort();
    }
}

/* Case A1: m_dat -> M_EXT transition via slirp_input */
static void test_case_a1_mdat_to_mext(void) {
    uint8_t expected[2400];
    uint8_t udp_pkt[8 + 2400];
    uint8_t frame[1600];
    const uint32_t src = 0x0a00020fu;
    const uint32_t dst = 0xc0000201u; /* 192.0.2.1 (TEST-NET-1; 10.0.2.2 alias is blocked by default) */

    reset_capture();
    fill_pattern(expected, sizeof(expected), 19);
    size_t udp_len = build_udp_datagram(udp_pkt, 41001, 42001,
                                        expected, sizeof(expected), src, dst);

    int f1 = build_eth_ip_frag(frame, 0x1111, 0, 1, 5, IPPROTO_UDP,
                               src, dst, udp_pkt, 1200);
    slirp_input(frame, f1);
    int f2 = build_eth_ip_frag(frame, 0x1111, 1200, 0, 5, IPPROTO_UDP,
                               src, dst, udp_pkt + 1200, udp_len - 1200);
    slirp_input(frame, f2);

    if (g_sendto_calls != 1 || g_last_send_len != sizeof(expected) ||
        memcmp(g_last_send_buf, expected, sizeof(expected)) != 0) {
        fprintf(stderr, "FAIL A1 m_dat->M_EXT: calls=%d len=%zu\n",
                g_sendto_calls, g_last_send_len);
        abort();
    }
    drain_udb();
    assert_clean_queues("A1");
}

/* Case A2: first fragment mbuf already has M_EXT before ip_reass (with and without realloc) */
static void test_case_a2_mext_already_set(int trigger_realloc) {
    uint8_t expected[2600];
    uint8_t udp_pkt[8 + 2600];
    uint8_t frame[1600];
    const uint32_t src = 0x0a00020fu;
    const uint32_t dst = 0xc0000201u; /* 192.0.2.1 (TEST-NET-1; 10.0.2.2 alias is blocked by default) */
    size_t payload_len = trigger_realloc ? 2600 : 2000;

    reset_capture();
    fill_pattern(expected, payload_len, trigger_realloc ? 37 : 53);
    size_t udp_len = build_udp_datagram(udp_pkt, 41002, 42002,
                                        expected, payload_len, src, dst);

    /* Allocate first fragment directly into an M_EXT mbuf (with 16B headroom
     * matching slirp_input's 2 + ETH_HLEN alignment) and feed into ip_input. */
    struct mbuf *m1 = m_get();
    assert(m1 != NULL);
    int init_size = trigger_realloc ? 2000 : 4000;
    m_inc(m1, init_size);
    assert((m1->m_flags & M_EXT) != 0);
    m1->m_data += 2 + 14;
    int ip1_len = build_ip_packet((uint8_t *)m1->m_data,
                                  trigger_realloc ? 0x2222 : 0x2223,
                                  0, 1, 5, IPPROTO_UDP,
                                  src, dst, udp_pkt, 1000);
    m1->m_len = ip1_len;
    ip_input(m1);

    if (trigger_realloc) {
        int f2 = build_eth_ip_frag(frame, 0x2222, 1000, 1, 5, IPPROTO_UDP,
                                   src, dst, udp_pkt + 1000, 800);
        slirp_input(frame, f2);
        int f3 = build_eth_ip_frag(frame, 0x2222, 1800, 0, 5, IPPROTO_UDP,
                                   src, dst, udp_pkt + 1800, udp_len - 1800);
        slirp_input(frame, f3);
    } else {
        int f2 = build_eth_ip_frag(frame, 0x2223, 1000, 0, 5, IPPROTO_UDP,
                                   src, dst, udp_pkt + 1000, udp_len - 1000);
        slirp_input(frame, f2);
    }

    if (g_sendto_calls != 1 || g_last_send_len != payload_len ||
        memcmp(g_last_send_buf, expected, payload_len) != 0) {
        fprintf(stderr, "FAIL A2 (realloc=%d): calls=%d len=%zu expected=%zu\n",
                trigger_realloc, g_sendto_calls, g_last_send_len, payload_len);
        abort();
    }
    drain_udb();
    assert_clean_queues(trigger_realloc ? "A2-realloc" : "A2-no-realloc");
}

/* Case A3: out-of-order fragments [0..1000), [2000..3008), [1000..2000) */
static void test_case_a3_out_of_order(void) {
    uint8_t expected[3000];
    uint8_t udp_pkt[8 + 3000];
    uint8_t frame[1600];
    const uint32_t src = 0x0a00020fu;
    const uint32_t dst = 0xc0000201u; /* 192.0.2.1 (TEST-NET-1; 10.0.2.2 alias is blocked by default) */

    reset_capture();
    fill_pattern(expected, sizeof(expected), 71);
    size_t udp_len = build_udp_datagram(udp_pkt, 41003, 42003,
                                        expected, sizeof(expected), src, dst);

    int f1 = build_eth_ip_frag(frame, 0x2224, 0, 1, 5, IPPROTO_UDP,
                               src, dst, udp_pkt, 1000);
    slirp_input(frame, f1);
    int f3 = build_eth_ip_frag(frame, 0x2224, 2000, 0, 5, IPPROTO_UDP,
                               src, dst, udp_pkt + 2000, udp_len - 2000);
    slirp_input(frame, f3);
    int f2 = build_eth_ip_frag(frame, 0x2224, 1000, 1, 5, IPPROTO_UDP,
                               src, dst, udp_pkt + 1000, 1000);
    slirp_input(frame, f2);

    if (g_sendto_calls != 1 || g_last_send_len != sizeof(expected) ||
        memcmp(g_last_send_buf, expected, sizeof(expected)) != 0) {
        fprintf(stderr, "FAIL A3 out-of-order: calls=%d len=%zu\n",
                g_sendto_calls, g_last_send_len);
        abort();
    }
    drain_udb();
    assert_clean_queues("A3");
}

/* Case B: CVE-2020-1983 m_cat when n->m_len > M_FREEROOM(m) + MINCSIZE */
static void test_case_b_mcat_overflow_and_edges(void) {
    struct mbuf *m = m_get();
    struct mbuf *n = m_get();
    assert(m != NULL && n != NULL);

    uint8_t part_a[1500];
    uint8_t part_b[5200];
    fill_pattern(part_a, sizeof(part_a), 11);
    fill_pattern(part_b, sizeof(part_b), 97);

    memcpy(m->m_data, part_a, sizeof(part_a));
    m->m_len = (int)sizeof(part_a);

    m_inc(n, (int)sizeof(part_b) + 64);
    assert(n->m_size >= (int)sizeof(part_b));
    memcpy(n->m_data, part_b, sizeof(part_b));
    n->m_len = (int)sizeof(part_b);

    /* Sanity: ensure n->m_len strictly exceeds M_FREEROOM(m) + MINCSIZE. */
    assert(n->m_len > M_FREEROOM(m) + MINCSIZE);

    m_cat(m, n);

    if (m->m_len != (int)(sizeof(part_a) + sizeof(part_b)) ||
        M_FREEROOM(m) < 0 ||
        memcmp(m->m_data, part_a, sizeof(part_a)) != 0 ||
        memcmp(m->m_data + sizeof(part_a), part_b, sizeof(part_b)) != 0) {
        fprintf(stderr, "FAIL B m_cat: m_len=%d freeroom=%ld\n",
                m->m_len, (long)M_FREEROOM(m));
        abort();
    }

    /* Zero-length n should be freed cleanly without touching m. */
    struct mbuf *n_empty = m_get();
    n_empty->m_len = 0;
    m_cat(m, n_empty);
    assert(m->m_len == (int)(sizeof(part_a) + sizeof(part_b)));

    /* Equal-size m_inc should be a no-op and must not promote m_dat -> M_EXT. */
    struct mbuf *m_eq = m_get();
    int orig_size = m_eq->m_size;
    m_inc(m_eq, orig_size);
    assert((m_eq->m_flags & M_EXT) == 0);
    assert(m_eq->m_size == orig_size);

    m_free(m);
    m_free(m_eq);
    assert_clean_queues("B");
}

/* Case C: oversized (> 65535 total IPv4 length) and 16-bit wrap fragments */
static void test_case_c_oversized_fragments(void) {
    uint8_t frame[1600];
    uint8_t payload[1500];
    const uint32_t src = 0x0a00020fu;
    const uint32_t dst = 0xc0000201u; /* 192.0.2.1 (TEST-NET-1; 10.0.2.2 alias is blocked by default) */
    fill_pattern(payload, sizeof(payload), 5);

    /* C1: Single fragment whose offset + len + hlen > 65535. */
    reset_capture();
    int f1 = build_eth_ip_frag(frame, 0x3331, 65520, 0, 5, IPPROTO_UDP,
                               src, dst, payload, 100);
    slirp_input(frame, f1);
    assert(g_sendto_calls == 0);
    assert_clean_queues("C1");

    /* C2: Every individual fragment has hlen + off + len <= 65535 AND
     * next (65500) <= 65535, but first_hlen (60) + next (65500) = 65560 > 65535. */
    reset_capture();
    int c2_0 = build_eth_ip_frag(frame, 0x3332, 0, 1, 15, IPPROTO_UDP,
                                 src, dst, payload, 1000);
    slirp_input(frame, c2_0);
    for (int k = 0; k < 43; ++k) {
        uint16_t off = (uint16_t)(1000 + k * 1480);
        int fk = build_eth_ip_frag(frame, 0x3332, off, 1, 5, IPPROTO_UDP,
                                   src, dst, payload, 1480);
        slirp_input(frame, fk);
    }
    int c2_last = build_eth_ip_frag(frame, 0x3332, 64640, 0, 5, IPPROTO_UDP,
                                    src, dst, payload, 860);
    slirp_input(frame, c2_last);
    assert(g_sendto_calls == 0);
    assert_clean_queues("C2");

    /* C3: trailing fragment causes total > 65535 (65120 + 456 = 65576);
     * dropped cleanly without delivery, and slowtimo reaps incomplete queue. */
    reset_capture();
    for (int k = 0; k < 44; ++k) {
        uint16_t off = (uint16_t)(k * 1480);
        int fk = build_eth_ip_frag(frame, 0x3333, off, 1, 5, IPPROTO_UDP,
                                   src, dst, payload, 1480);
        slirp_input(frame, fk);
    }
    int c3_last = build_eth_ip_frag(frame, 0x3333, 65120, 0, 5, IPPROTO_UDP,
                                    src, dst, payload, 456);
    slirp_input(frame, c3_last);
    assert(g_sendto_calls == 0);
    for (int t = 0; t < IPFRAGTTL; ++t) {
        ip_slowtimo();
    }
    assert_clean_queues("C3");

    /* C4: Incomplete fragment queue expires cleanly via ip_slowtimo(). */
    reset_capture();
    int c4 = build_eth_ip_frag(frame, 0x3334, 0, 1, 5, IPPROTO_UDP,
                               src, dst, payload, 200);
    slirp_input(frame, c4);
    assert(ipq.ip_link.next != &ipq.ip_link);
    for (int t = 0; t < IPFRAGTTL; ++t) {
        ip_slowtimo();
    }
    assert_clean_queues("C4");
}

int main(int argc, char **argv) {
    assert(argc == 3);
    snprintf(g_resolv_path, sizeof(g_resolv_path), "%s", argv[1]);
    FILE *fp = fopen(g_resolv_path, "w");
    assert(fp != NULL);
    fputs("nameserver 192.0.2.10\n", fp);
    fclose(fp);

    assert(slirp_init() == 0);

    const char *which = argv[2];
    if (strcmp(which, "all") == 0 || strcmp(which, "a") == 0) {
        test_case_a1_mdat_to_mext();
        test_case_a2_mext_already_set(0);
        test_case_a2_mext_already_set(1);
        test_case_a3_out_of_order();
    }
    if (strcmp(which, "all") == 0 || strcmp(which, "b") == 0) {
        test_case_b_mcat_overflow_and_edges();
    }
    if (strcmp(which, "all") == 0 || strcmp(which, "c") == 0) {
        test_case_c_oversized_fragments();
    }

    printf("PASS test_slirp_reass_asan (%s)\n", which);
    return 0;
}
"""


class SlirpReassAsanTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls._tmp = tempfile.TemporaryDirectory()
        td = Path(cls._tmp.name)
        (td / "config.h").write_text(CONFIG_H, encoding="utf-8")
        (td / "printer.h").write_text(PRINTER_H, encoding="utf-8")
        (td / "harness.c").write_text(TEST_HARNESS_C, encoding="utf-8")

        cc = os.environ.get("CC", "cc")
        san_flags = [
            "-fsanitize=address,undefined",
            "-fno-omit-frame-pointer",
            "-g",
        ]
        base_flags = [
            "-std=gnu99", "-fno-strict-aliasing", "-O1", "-w",
            *san_flags,
            "-I" + str(td), "-I" + str(SLIRP_DIR),
        ]
        objs = []
        for src in SLIRP_SRCS:
            obj = td / (src + ".o")
            extra = []
            if src == "slirp.c":
                extra.append("-Dfopen=test_fopen")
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
        cls._exe = td / "test_slirp_reass_asan"
        subprocess.run(
            [cc, *san_flags, *objs, str(hobj), "-o", str(cls._exe)],
            check=True,
            timeout=120,
        )
        cls._resolv = td / "resolv.conf"

    @classmethod
    def tearDownClass(cls):
        cls._tmp.cleanup()

    def _run_case(self, case):
        proc = subprocess.run(
            [str(self._exe), str(self._resolv), case],
            capture_output=True,
            text=True,
            timeout=30,
        )
        if proc.returncode != 0:
            self.fail(
                f"test_slirp_reass_asan ({case}) failed (rc={proc.returncode}):\n"
                f"{proc.stdout}\n{proc.stderr}"
            )
        self.assertIn(f"PASS test_slirp_reass_asan ({case})", proc.stdout)

    def test_case_a_ip_reass_stale_delta(self):
        self._run_case("a")

    def test_case_b_mcat_overflow(self):
        self._run_case("b")

    def test_case_c_oversized_fragments(self):
        self._run_case("c")


if __name__ == "__main__":
    unittest.main()
