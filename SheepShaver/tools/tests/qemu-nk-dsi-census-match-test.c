/* Host-only fixture for qemu-nk-dsi-census-match.h (#1983). It exercises the
 * exact matcher, verdicts and report text qemu-nk-dsi-census-plugin.c uses, with
 * synthetic addresses and counts. It is NOT guest evidence: it proves the key
 * and the UNMEASURED rule, not what the oracle executes. Run by
 * test_qemu_nk_dsi_census_match.py. */
#undef NDEBUG
#include <assert.h>
#include <string.h>

#include "qemu-nk-dsi-census-match.h"

static const uint32_t IR1 = NK_CENSUS_QEMU_ROM_IR1_BASE;

static void expect_match(uint64_t va, uint32_t want_ss, int want_alias)
{
    int alias = 99;
    int i = nk_census_match(nk_census_sites, NK_CENSUS_N_SITES, va, IR1, &alias);
    assert(i >= 0);
    assert(nk_census_sites[i] == want_ss);
    assert(alias == want_alias);
}

static void expect_miss(uint64_t va)
{
    int alias = 99;
    assert(nk_census_match(nk_census_sites, NK_CENSUS_N_SITES, va, IR1, &alias) == -1);
    assert(alias == NK_ALIAS_NONE);
}

static void test_aliases(void)
{
    /* The two #1970 sites, under the address the ROM actually executes at
     * with IR=1 (the #1983 defect) and the old physical key. */
    expect_match(0xffcf50f4u, 0x500f50f4u, NK_ALIAS_IR1);
    expect_match(0xffcf5108u, 0x500f5108u, NK_ALIAS_IR1);
    expect_match(0x00cf50f4u, 0x500f50f4u, NK_ALIAS_IR0);
    expect_match(0x00cf5108u, 0x500f5108u, NK_ALIAS_IR0);
    /* First and last table entries. */
    expect_match(0xffcf4e68u, 0x500f4e68u, NK_ALIAS_IR1);
    expect_match(0x00cf514cu, 0x500f514cu, NK_ALIAS_IR0);
    /* The pre-#1983 key was physical-only: prove it could not see IR=1. */
    assert(nk_census_alias_addr(0x500f50f4u, NK_ALIAS_IR0, IR1) == 0x500f50f4u - 0x4F400000u);
    assert(nk_census_alias_addr(0x500f50f4u, NK_ALIAS_IR0, IR1) != 0xffcf50f4u);
    assert(nk_census_alias_addr(0x500f50f4u, NK_ALIAS_IR1, IR1) == 0x500f50f4u + 0xAFC00000u);
}

static void test_misses(void)
{
    expect_miss(0x500f50f4u);        /* the SheepShaver address is not a QEMU alias */
    expect_miss(0xffcf50f5u);        /* off by one byte                            */
    expect_miss(0xffcf5100u);        /* 0x500f5100 is inside the span, not a site  */
    expect_miss(0x00cf5100u);
    expect_miss(0xffcf4e64u);        /* just below the table                       */
    expect_miss(0xffcf5150u);        /* just above the table                       */
    expect_miss(0x1ffcf50f4ull);     /* upper bits set: never truncated into a hit */
    expect_miss(0x100cf50f4ull);
    expect_miss(0x00f132c0u);        /* the DSI handler entry is not a copy site   */
    expect_miss(0xffce2544u);        /* the control is not a copy site             */
}

static void test_table_and_uniqueness(void)
{
    assert(NK_CENSUS_N_SITES == 57);
    for (size_t i = 0; i < NK_CENSUS_N_SITES; i++) {
        if (i)
            assert(nk_census_sites[i] > nk_census_sites[i - 1]);
        for (int a = 0; a < NK_ALIAS_COUNT; a++) {
            int got = 99;
            uint32_t va = nk_census_alias_addr(nk_census_sites[i], a, IR1);
            assert(nk_census_match(nk_census_sites, NK_CENSUS_N_SITES, va, IR1, &got) == (int)i);
            assert(got == a);
        }
    }
    /* The control must be distinct from every site under every alias pair,
     * or a site execution would be counted as the witness for itself. */
    const uint32_t control = NK_CENSUS_CONTROL_SS_DEFAULT;
    for (int a = 0; a < NK_ALIAS_COUNT; a++)
        assert(nk_census_match(nk_census_sites, NK_CENSUS_N_SITES,
                               nk_census_alias_addr(control, a, IR1), IR1, NULL) == -1);
}

static void test_control(void)
{
    const uint32_t control = NK_CENSUS_CONTROL_SS_DEFAULT;
    int alias = 99;
    assert(control == 0x500e2544u);
    /* The retained oracle trace ran it at 0xffce2544 (IR=1). */
    assert(nk_census_match(&control, 1, 0xffce2544u, IR1, &alias) == 0 && alias == NK_ALIAS_IR1);
    assert(nk_census_match(&control, 1, 0x00ce2544u, IR1, &alias) == 0 && alias == NK_ALIAS_IR0);
    assert(nk_census_match(&control, 1, 0xffce2548u, IR1, &alias) == -1);
    /* A wrong IR=1 base starves both control and sites alike: that is what
     * makes a control-zero the right verdict for a mis-keyed run. */
    const uint32_t other = 0xfff00000u;
    assert(nk_census_match(&control, 1, 0xffce2544u, other, &alias) == -1);
    assert(nk_census_match(nk_census_sites, NK_CENSUS_N_SITES, 0xffcf50f4u, other, &alias) == -1);
    assert(nk_census_match(nk_census_sites, NK_CENSUS_N_SITES, 0xfffF50f4u, other, &alias) >= 0);
    assert(alias == NK_ALIAS_IR1);
}

static const char *exec_s(struct nk_census_counts c)
{
    static char b[64];
    nk_census_format_count(b, sizeof(b), c.site_exec, nk_census_site_exec_unmeasured(&c));
    return b;
}

static const char *dsi_s(struct nk_census_counts c)
{
    static char b[64];
    nk_census_format_count(b, sizeof(b), c.site_dsi, nk_census_site_dsi_unmeasured(&c));
    return b;
}

static void test_verdicts(void)
{
    /* The retained I1170 shape: handler hot, nothing at the sites, and (as
     * this fix would have shown) no control. Both zeros are UNMEASURED. */
    struct nk_census_counts retained = {9903, 0, 0, 0};
    assert(!strcmp(exec_s(retained), "UNMEASURED(control-zero)"));
    assert(!strcmp(dsi_s(retained), "UNMEASURED(control-zero)"));

    struct nk_census_counts none = {0, 0, 0, 0};
    assert(!strcmp(exec_s(none), "UNMEASURED(control-zero)"));
    assert(!strcmp(dsi_s(none), "UNMEASURED(control-zero)"));

    /* Control live, sites never ran: the exec zero is real; the DSI zero is
     * not, because code that never ran could not fault. */
    struct nk_census_counts not_run = {6231, 507, 0, 0};
    assert(!strcmp(exec_s(not_run), "0"));
    assert(!strcmp(dsi_s(not_run), "UNMEASURED(sites-not-executed)"));

    /* Control and sites live but the DSI handler never counted. */
    struct nk_census_counts no_handler = {0, 507, 1000, 0};
    assert(!strcmp(exec_s(no_handler), "1000"));
    assert(!strcmp(dsi_s(no_handler), "UNMEASURED(dsi-handler-zero)"));

    /* Every witness live: the zero is a measured negative. */
    struct nk_census_counts negative = {6231, 507, 1000, 0};
    assert(!strcmp(dsi_s(negative), "0"));

    /* Non-zero counts never need a witness. */
    struct nk_census_counts hits = {0, 0, 12, 3};
    assert(!strcmp(exec_s(hits), "12"));
    assert(!strcmp(dsi_s(hits), "3"));
}

static void test_report(void)
{
    static uint64_t site_exec[NK_CENSUS_N_SITES][NK_ALIAS_COUNT];
    uint64_t control[NK_ALIAS_COUNT] = {0, 0}, dsi_alias[NK_ALIAS_COUNT] = {0, 0};
    char buf[8192];

    /* Retained shape: must not print a bare 0 for either census. */
    struct nk_census_counts retained = {9903, 0, 0, 0};
    size_t n = nk_census_format_report(buf, sizeof(buf), &retained, control, dsi_alias,
                                       (const uint64_t (*)[NK_ALIAS_COUNT])site_exec,
                                       nk_census_sites, NK_CENSUS_N_SITES,
                                       NK_CENSUS_CONTROL_SS_DEFAULT, IR1);
    assert(n == strlen(buf));
    assert(strstr(buf, "[NK-DSI-CENSUS] atexit: hits=9903 site_hits=UNMEASURED(control-zero) "));
    assert(strstr(buf, "[SITE-EXEC-CENSUS] atexit: control_ss=0x500e2544 control_exec_ir0=0 "
                       "control_exec_ir1=0 ir1_rom_base=0xffc00000 "
                       "site_exec_total=UNMEASURED(control-zero) nonzero_sites=(none)\n"));
    assert(!strstr(buf, "site_exec_total=0"));
    assert(!strstr(buf, "site_hits=0"));

    /* Live run: per-alias rows are listed. */
    site_exec[48][NK_ALIAS_IR1] = 5;   /* 0x500f50f4 */
    site_exec[52][NK_ALIAS_IR1] = 7;   /* 0x500f5108 */
    site_exec[52][NK_ALIAS_IR0] = 1;
    control[NK_ALIAS_IR1] = 507;
    dsi_alias[NK_ALIAS_IR1] = 2;
    assert(nk_census_sites[48] == 0x500f50f4u && nk_census_sites[52] == 0x500f5108u);
    struct nk_census_counts live = {6231, 507, 13, 2};
    nk_census_format_report(buf, sizeof(buf), &live, control, dsi_alias,
                            (const uint64_t (*)[NK_ALIAS_COUNT])site_exec,
                            nk_census_sites, NK_CENSUS_N_SITES,
                            NK_CENSUS_CONTROL_SS_DEFAULT, IR1);
    assert(strstr(buf, "hits=6231 site_hits=2 site_hits_ir0=0 site_hits_ir1=2 "));
    assert(strstr(buf, "control_exec_ir1=507 "));
    assert(strstr(buf, "site_exec_total=13 nonzero_sites="
                       "0x500f50f4@ir1:5 0x500f5108@ir0:1 0x500f5108@ir1:7 \n"));

    /* A tiny buffer truncates, terminated, without overrunning. */
    char small[40];
    memset(small, 'X', sizeof(small));
    size_t m = nk_census_format_report(small, 32, &live, control, dsi_alias,
                                       (const uint64_t (*)[NK_ALIAS_COUNT])site_exec,
                                       nk_census_sites, NK_CENSUS_N_SITES,
                                       NK_CENSUS_CONTROL_SS_DEFAULT, IR1);
    assert(m <= 31 && small[m] == '\0' && small[32] == 'X');
}

static void test_q2(void)
{
    assert(nk_q2_classify_leaf(0x00f17e20) == NK_LEAF_VECTOR);
    assert(nk_q2_classify_leaf(0x00f1861c) == NK_LEAF_VECTOR);
    assert(nk_q2_classify_leaf(0x00f18620) == NK_LEAF_OTHER);
    assert(nk_q2_classify_leaf(0x00f17e1c) == NK_LEAF_OTHER);
    assert(nk_q2_classify_leaf(0x00f15d34) == NK_LEAF_SCALAR);
    assert(nk_q2_classify_leaf(0x00f15edc) == NK_LEAF_SCALAR);
    assert(nk_q2_classify_leaf(0x00f15ee0) == NK_LEAF_OTHER);
    assert(nk_q2_classify_leaf(0xffcf50f4) == NK_LEAF_OTHER);
    uint32_t b = 0, z = 0;
    assert(!nk_q2_htab_from_sdr1(0, &b, &z));
    assert(nk_q2_htab_from_sdr1(0x0fc0001f, &b, &z) && b == 0x0fc00000u && z == 0x200000u);
    assert(nk_q2_htab_word0(0x0fc00000, 4, b, z) == 0);
    assert(nk_q2_htab_word0(0x0fc00008, 4, b, z) == 1);
    assert(nk_q2_htab_word0(0x0fc00004, 4, b, z) == -1);   /* word 1 */
    assert(nk_q2_htab_word0(0x0fc00008, 2, b, z) == -1);   /* not a word store */
    assert(nk_q2_htab_word0(0x0fe00000, 4, b, z) == -1);   /* past the end */
    assert(nk_q2_htab_word0(0x0fbffff8, 4, b, z) == -1);
    assert(nk_q2_htab_word0(0x0fdffff8, 4, b, z) == 0x3ffff);
    assert(nk_q2_nk_unmeasured(0, 0) != NULL);
    assert(nk_q2_nk_unmeasured(0, 5) == NULL);
    assert(nk_q2_nk_unmeasured(3, 0) == NULL);
}

int main(void)
{
    test_aliases();
    test_misses();
    test_table_and_uniqueness();
    test_control();
    test_verdicts();
    test_report();
    test_q2();
    puts("qemu-nk-dsi-census-match-test: PASS");
    return 0;
}
