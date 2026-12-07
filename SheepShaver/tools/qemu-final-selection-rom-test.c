#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include "qemu-final-selection-rom.h"

static void put32(uint8_t *p, uint32_t off, uint32_t v)
{
    p[off] = v >> 24; p[off + 1] = v >> 16; p[off + 2] = v >> 8; p[off + 3] = v;
}

static void put_entry(uint8_t *rom, uint32_t off)
{
    put32(rom, off, 0x7d084378u); put32(rom, off + 0x17c, 0x38600000u);
    put32(rom, off + 0x180, 0x48000008u); put32(rom, off + 0x188, 0x7d1042a6u);
    put32(rom, off + 0x1c0, 0x4bffa4b0u); put32(rom, off + 0x5e8, 0x4800acf5u);
    put32(rom, off + 0x5ec, 0x4bfffb90u);
}

static void put_scheduler(uint8_t *rom, uint32_t off)
{
    put32(rom, off, 0x7d9ef800u); put32(rom, off + 4, 0x572806f7u);
    put32(rom, off + 8, 0x408200f8u); put32(rom, off + 12, 0x408200f4u);
    put32(rom, off + 0x10, 0x60000000u); put32(rom, off + 0x100, 0x60000001u);
    put32(rom, off + 0x200, 0x80de0088u); put32(rom, off + 0x204, 0x60000002u);
    put32(rom, off + 0x300, 0x7d5a03a6u); put32(rom, off + 0x304, 0x7d7b03a6u);
    put32(rom, off + 0x320, 0x4c000064u);
}

struct MockIo { unsigned mode, calls; };
enum { MOCK_GOOD, MOCK_READ_FAIL, MOCK_SHORT, MOCK_UNSTABLE, MOCK_SPLIT,
       MOCK_ADJACENT_VA_DISJOINT_PA, MOCK_POST_READ_UNSTABLE,
       MOCK_PHYS_TOP_WRAP };

static int mock_translate(void *opaque, uint32_t a, uint64_t *p)
{
    struct MockIo *m = opaque;
    const unsigned page = (a - NS_QFS_ROM_BASE) / NS_QFS_ROM_PAGE;
    if (page < 16 || page >= 16 + NS_QFS_ROM_MIN_PAGES) return 0;
    *p = a;
    if (m->mode == MOCK_UNSTABLE && page == 16 && ++m->calls == 3) ++*p;
    if (m->mode == MOCK_POST_READ_UNSTABLE && page == 16 && ++m->calls == 5) ++*p;
    if (m->mode == MOCK_SPLIT && page == 16 &&
        (a & (NS_QFS_ROM_PAGE - 1u)) == NS_QFS_ROM_PAGE - 1u) ++*p;
    if (m->mode == MOCK_ADJACENT_VA_DISJOINT_PA && page >= 17) *p += 0x1000u;
    if (m->mode == MOCK_PHYS_TOP_WRAP && page == 16)
        *p = (a & (NS_QFS_ROM_PAGE - 1u)) ? UINT64_MAX : UINT64_MAX - 100u;
    return 1;
}

static int mock_read(void *opaque, uint32_t a, uint8_t *dst, size_t *len)
{
    struct MockIo *m = opaque; (void)a;
    if (m->mode == MOCK_READ_FAIL) { *len = 777; return 0; }
    *len = m->mode == MOCK_SHORT ? 7 : NS_QFS_ROM_PAGE;
    memset(dst, 0, *len); return 1;
}

struct MockProbe { unsigned calls; };
static int mock_probe_vread(void *opaque, uint32_t addr, size_t bytes, size_t *len)
{
    struct MockProbe *m = opaque;
    assert(m->calls++ == 0 && addr == NS_QFS_ROM_BASE && bytes == 1);
    *len = 1; return 0;
}
static unsigned mock_probe_hread(void *opaque, uint64_t addr, size_t bytes,
                                 size_t *len)
{
    struct MockProbe *m = opaque;
    assert((m->calls == 1 || m->calls == 2) && addr == 0x12345000u);
    assert(bytes == (m->calls == 1 ? 1u : NS_QFS_ROM_PAGE));
    *len = bytes; return ++m->calls == 2 ? 4u : 0u;
}

static void test_failure_probe(void)
{
    const struct NsQfsInventoryFailure failure = {
        NS_QFS_ROM_BASE, 0x12345000u, 0x12345fffu, 1
    };
    struct NsQfsReadFailureProbe result;
    struct MockProbe mock = { 0 };
    ns_qfs_probe_read_failure(&mock, mock_probe_vread, mock_probe_hread,
                               &failure, &result);
    assert(mock.calls == 3 && !result.vaddr1_ok && result.vaddr1_len == 1);
    assert(result.hw1_result == 4 && result.hw1_len == 1);
    assert(result.hwpage_result == 0 && result.hwpage_len == NS_QFS_ROM_PAGE);
}

static void test_inventory(void)
{
    uint8_t *rom = calloc(1, NS_QFS_ROM_SIZE);
    uint8_t readable[NS_QFS_ROM_PAGES]; unsigned failed = ~0u;
    struct NsQfsInventoryFailure failure;
    struct MockIo m = { MOCK_GOOD, 0 };
    memset(readable, 0, sizeof(readable));
    memset(&failure, 0, sizeof(failure));
    assert(ns_qfs_inventory(&m, mock_translate, mock_read, rom, readable,
                            &failed, &failure) == NS_QFS_ROM_OK);
    assert(!failure.valid);
    assert(readable[16] && !readable[15]);
    m.mode = MOCK_READ_FAIL; memset(readable, 0, sizeof(readable));
    assert(ns_qfs_inventory(&m, mock_translate, mock_read, rom, readable,
                            &failed, &failure) == NS_QFS_ROM_PAGE_READ);
    assert(failure.valid && failure.vaddr == NS_QFS_ROM_BASE + 16 * NS_QFS_ROM_PAGE &&
           failure.phys_first == failure.vaddr &&
           failure.phys_last == failure.vaddr + NS_QFS_ROM_PAGE - 1u);
    m.mode = MOCK_SHORT;
    assert(ns_qfs_inventory(&m, mock_translate, mock_read, rom, readable,
                            &failed, NULL) == NS_QFS_ROM_PAGE_SHORT);
    m.mode = MOCK_UNSTABLE; m.calls = 0;
    assert(ns_qfs_inventory(&m, mock_translate, mock_read, rom, readable,
                            &failed, NULL) == NS_QFS_ROM_TRANSLATION_UNSTABLE);
    m.mode = MOCK_SPLIT; m.calls = 0;
    assert(ns_qfs_inventory(&m, mock_translate, mock_read, rom, readable,
                            &failed, NULL) == NS_QFS_ROM_PAGE_NONCONTIGUOUS);
    m.mode = MOCK_ADJACENT_VA_DISJOINT_PA; m.calls = 0;
    assert(ns_qfs_inventory(&m, mock_translate, mock_read, rom, readable,
                            &failed, NULL) == NS_QFS_ROM_PAGE_NONCONTIGUOUS);
    m.mode = MOCK_POST_READ_UNSTABLE; m.calls = 0;
    assert(ns_qfs_inventory(&m, mock_translate, mock_read, rom, readable,
                            &failed, NULL) == NS_QFS_ROM_TRANSLATION_UNSTABLE);
    m.mode = MOCK_PHYS_TOP_WRAP; m.calls = 0;
    assert(ns_qfs_inventory(&m, mock_translate, mock_read, rom, readable,
                            &failed, NULL) == NS_QFS_ROM_PAGE_NONCONTIGUOUS);
    free(rom);
}

struct MockWords {
    uint32_t base, addresses[8], words[8];
    int fail_index, corrupt_index;
};

static int mock_read_word(void *opaque, uint32_t address, uint32_t *word)
{
    struct MockWords *m = opaque;
    unsigned index;
    for (index = 0; index < 8 && m->addresses[index] != address; ++index) {}
    if (index == 8) return 0;
    if ((int)index == m->fail_index) return 0;
    *word = m->words[index] ^ ((int)index == m->corrupt_index ? 1u : 0u);
    return 1;
}

static void test_live_authority(void)
{
    static const uint32_t entry_rel[] = { 0, 0x17c, 0x180, 0x188, 0x1c0, 0x5e8, 0x5ec };
    static const uint32_t seq_rel[] = { 0, 4, 8, 12 };
    static const struct {
        enum NsQfsLiveSeam seam; unsigned count; const uint32_t *rel;
        const char *read_reason, *mismatch_reason;
    } cases[] = {
        { NS_QFS_SEAM_ENTRY, 7, entry_rel, "live-entry-read", "live-entry-content" },
        { NS_QFS_SEAM_DECISION, 4, seq_rel, "decision-quartet-read", "decision-quartet" },
        { NS_QFS_SEAM_FAST_PATH, 1, seq_rel, "fast-path-word-read", "fast-path-word" },
        { NS_QFS_SEAM_FULL_PATH, 1, seq_rel, "full-path-word-read", "full-path-word" },
        { NS_QFS_SEAM_CB, 2, seq_rel, "cb-boundary-read", "cb-boundary-word" },
        { NS_QFS_SEAM_MTSRR0, 1, seq_rel, "mtsrr0-word-read", "mtsrr0-word" },
        { NS_QFS_SEAM_MTSRR1, 1, seq_rel, "mtsrr1-word-read", "mtsrr1-word" },
        { NS_QFS_SEAM_RFI, 1, seq_rel, "rfi-word-read", "rfi-word" },
    };
    struct NsQfsRomPlan p; memset(&p, 0, sizeof(p));
    for (unsigned i = 0; i < 7; ++i) p.entry_words[i] = 0x10000000u + i;
    for (unsigned i = 0; i < 4; ++i) p.decision_words[i] = 0x20000000u + i;
    p.fast_word = 0x30000001u; p.full_word = 0x30000002u;
    p.cb_load_word = 0x40000001u; p.cb_after_word = 0x40000002u;
    p.mtsrr0_word = 0x50000001u; p.mtsrr1_word = 0x50000002u;
    p.rfi_word = 0x60000001u;
    struct MockWords m; memset(&m, 0, sizeof(m));
    m.base = 0x1000u; m.fail_index = m.corrupt_index = -1;
    for (unsigned c = 0; c < sizeof(cases) / sizeof(cases[0]); ++c) {
        memset(m.addresses, 0, sizeof(m.addresses));
        for (unsigned i = 0; i < cases[c].count; ++i)
            m.addresses[i] = m.base + cases[c].rel[i];
        const uint32_t *expected = cases[c].seam == NS_QFS_SEAM_ENTRY ? p.entry_words :
            cases[c].seam == NS_QFS_SEAM_DECISION ? p.decision_words : NULL;
        uint32_t local[2];
        if (!expected) {
            local[0] = cases[c].seam == NS_QFS_SEAM_FAST_PATH ? p.fast_word :
                cases[c].seam == NS_QFS_SEAM_FULL_PATH ? p.full_word :
                cases[c].seam == NS_QFS_SEAM_CB ? p.cb_load_word :
                cases[c].seam == NS_QFS_SEAM_MTSRR0 ? p.mtsrr0_word :
                cases[c].seam == NS_QFS_SEAM_MTSRR1 ? p.mtsrr1_word : p.rfi_word;
            local[1] = p.cb_after_word; expected = local;
        }
        memcpy(m.words, expected, cases[c].count * sizeof(uint32_t));
        unsigned failed = ~0u; const char *reason = (const char *)1;
        assert(ns_qfs_verify_seam(&m, mock_read_word, &p, cases[c].seam,
            m.base, &reason, &failed) == NS_QFS_LIVE_OK && reason == NULL);
        for (unsigned bad = 0; bad < cases[c].count; ++bad) {
            m.corrupt_index = (int)bad;
            assert(ns_qfs_verify_seam(&m, mock_read_word, &p, cases[c].seam,
                m.base, &reason, &failed) == NS_QFS_LIVE_REJECT &&
                failed == bad && !strcmp(reason, cases[c].mismatch_reason));
            m.corrupt_index = -1; m.fail_index = (int)bad;
            assert(ns_qfs_verify_seam(&m, mock_read_word, &p, cases[c].seam,
                m.base, &reason, &failed) == NS_QFS_LIVE_UNAVAILABLE &&
                failed == bad && !strcmp(reason, cases[c].read_reason));
            m.fail_index = -1;
        }
    }
}

int main(void)
{
    test_inventory();
    test_failure_probe();
    test_live_authority();
    uint32_t relocated;
    assert(!ns_qfs_relocate(0, -1, &relocated));
    assert(!ns_qfs_relocate(UINT32_MAX, 1, &relocated));
    assert(ns_qfs_relocate(UINT32_MAX, 0, &relocated) && relocated == UINT32_MAX);
    assert(!ns_qfs_relocate_add(UINT32_MAX - 3u, 4u, 0, &relocated));
    uint8_t *rom = calloc(1, NS_QFS_ROM_SIZE);
    uint8_t readable[NS_QFS_ROM_PAGES]; memset(readable, 0, sizeof(readable));
    for (unsigned i = 16; i < 16 + NS_QFS_ROM_MIN_PAGES; ++i) readable[i] = 1;
    struct NsQfsRomPlan p; memset(&p, 0, sizeof(p));
    assert(ns_qfs_scan_rom(rom, readable, &p) == NS_QFS_ROM_NO_ENTRY);

    put_entry(rom, 0x20000u); put_scheduler(rom, 0x100000u);
    memset(&p, 0, sizeof(p));
    assert(ns_qfs_scan_rom(rom, readable, &p) == NS_QFS_ROM_OK);
    assert(p.entry_matches == 1 && p.scheduler_matches == 1);
    assert(p.live_decision == NS_QFS_LIVE_ENTRY + 0xe0000u);
    assert(p.live_cb == p.live_decision + 0x200u && p.cb_offset == 0x88u);
    assert(p.fast_word == 0x60000000u && p.full_word == 0x60000001u);
    assert(p.decision_words[0] == 0x7d9ef800u &&
           p.decision_words[3] == 0x408200f4u);
    assert(p.cb_load_word == 0x80de0088u && p.rfi_word == 0x4c000064u);

    put_scheduler(rom, 0x120000u); memset(&p, 0, sizeof(p));
    assert(ns_qfs_scan_rom(rom, readable, &p) == NS_QFS_ROM_AMBIGUOUS_SCHEDULER);
    memset(rom + 0x120000u, 0, NS_QFS_SCAN_BYTES);
    put_entry(rom, 0x30000u); memset(&p, 0, sizeof(p));
    assert(ns_qfs_scan_rom(rom, readable, &p) == NS_QFS_ROM_AMBIGUOUS_ENTRY);

    memset(readable, 0, sizeof(readable)); readable[16] = 1;
    memset(&p, 0, sizeof(p));
    assert(ns_qfs_extent(readable, &p) == NS_QFS_ROM_SHORT_EXTENT);
    for (unsigned i = 16; i < 16 + NS_QFS_ROM_MIN_PAGES; ++i) readable[i] = 1;
    readable[300] = 0; readable[700] = 1;
    memset(&p, 0, sizeof(p));
    assert(ns_qfs_extent(readable, &p) == NS_QFS_ROM_MULTIPLE_RUNS);
    free(rom); return 0;
}
