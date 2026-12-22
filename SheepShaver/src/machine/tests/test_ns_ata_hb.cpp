/*
 *  test_ns_ata_hb.cpp -- the #2604 ATA heartbeat suffix (ns_ata_hb.h).
 *
 *  Pins the rendered text and the bounded append.  Standalone: no emulator, no assets.
 */
#include "ns_ata_hb.h"

#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <string>

static int g_checks = 0;
#define CHECK(cond, what)                                                    \
    do {                                                                     \
        g_checks++;                                                          \
        if (!(cond)) {                                                       \
            fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, what);     \
            exit(1);                                                         \
        }                                                                    \
    } while (0)

int main()
{
    ns_ata_hb::Counts c = {};
    c.identify = 5; c.reads = 6438; c.sectors = 115227; c.packets = 0; c.irq_raises = 6447;
    c.irq_pending = false; c.irq_asserted = false;
    c.have_pic = true; c.pic_raises = 115727; c.pic_iacks = 115727; c.pic_eois = 115727;

    {
        char buf[200] = " pre";
        ns_ata_hb::format(c, buf, sizeof buf);
        CHECK(std::string(buf) ==
              " pre ata=id:5 rd:6438/115227sec pkt:0 irq:6447(p0a0) clr:0 nien:0 0d=r:115727/i:115727/e:115727",
              "full rendering, appended");
    }
    {
        /* No registered PIC: the 0d= field is absent, not printed as zeros. */
        ns_ata_hb::Counts d = c; d.have_pic = false;
        char buf[200] = "";
        ns_ata_hb::format(d, buf, sizeof buf);
        CHECK(std::string(buf) == " ata=id:5 rd:6438/115227sec pkt:0 irq:6447(p0a0) clr:0 nien:0",
              "no-PIC rendering");
    }
    {
        /* nIEN masking: pending without asserted is visible. */
        ns_ata_hb::Counts d = {}; d.irq_pending = true;
        char buf[200] = "";
        ns_ata_hb::format(d, buf, sizeof buf);
        CHECK(strstr(buf, "irq:0(p1a0)") != NULL, "pending-not-asserted rendering");
    }
    {
        /* #2604/#2524: a swallowed completion shows on the live line. */
        ns_ata_hb::Counts d = c; d.irq_cleared_before_iack = 1;
        char buf[200] = "";
        ns_ata_hb::format(d, buf, sizeof buf);
        CHECK(strstr(buf, "irq:6447(p0a0) clr:1 nien:0 0d=") != NULL, "clr rendering");
    }
    {
        ns_ata_hb::Counts d = c; d.nien = true;
        char buf[200] = "";
        ns_ata_hb::format(d, buf, sizeof buf);
        CHECK(strstr(buf, " nien:1 0d=") != NULL, "nien rendering");
    }
    for (size_t len = 1; len < 90; len++) {
        char buf[96];
        memset(buf, 'x', sizeof buf);
        buf[0] = 0;
        ns_ata_hb::format(c, buf, len);
        CHECK(strlen(buf) < len, "bounded append stays terminated");
        CHECK(buf[len] == 'x', "no write past buflen");
    }
    {
        char buf[8] = "1234567";   /* already full */
        CHECK(ns_ata_hb::format(c, buf, sizeof buf) == 0 && strcmp(buf, "1234567") == 0,
              "full buffer untouched");
    }

    {
        /* PIC + IPL state: the two readings that separate a stuck in-service source from a
         * masked one, and a post the emulator never saw from a retirement the NK never saw. */
        ns_ata_hb::PicState s = {};
        s.have_pic = true; s.ctpr = 0; s.raised_bits = 0; s.servicing_bits = 0x2000;
        s.src0d_masked = false; s.have_ipl = true; s.ipl_live = 0x8002; s.ipl_forge = 0;
        char buf[200] = " x";
        ns_ata_hb::format_pic(s, buf, sizeof buf);
        CHECK(std::string(buf) == " x picst=ctpr:0 rsd:0 svc:2000 0d:E ipl=8002/0000",
              "pic+ipl rendering");
        ns_ata_hb::PicState t = s; t.have_ipl = false; t.src0d_masked = true;
        char b2[200] = "";
        ns_ata_hb::format_pic(t, b2, sizeof b2);
        CHECK(std::string(b2) == " picst=ctpr:0 rsd:0 svc:2000 0d:M", "no-IPL rendering");
        ns_ata_hb::PicState u = {};
        char b3[16] = "";
        CHECK(ns_ata_hb::format_pic(u, b3, sizeof b3) == 0 && b3[0] == 0, "nothing known, nothing printed");
        for (size_t len = 1; len < 70; len++) {
            char bb[80];
            memset(bb, 'x', sizeof bb);
            bb[0] = 0;
            ns_ata_hb::format_pic(s, bb, len);
            CHECK(strlen(bb) < len, "pic bounded append stays terminated");
            CHECK(bb[len] == 'x', "pic no write past buflen");
        }
    }

    printf("test_ns_ata_hb: %d checks passed\n", g_checks);
    return 0;
}
