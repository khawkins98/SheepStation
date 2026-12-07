#ifndef NEWSHEEP_QEMU_FINAL_SELECTION_ROM_H
#define NEWSHEEP_QEMU_FINAL_SELECTION_ROM_H

#include <stddef.h>
#include <stdint.h>

#define NS_QFS_ROM_BASE 0xffc00000u
#define NS_QFS_ROM_SIZE 0x00400000u
#define NS_QFS_ROM_PAGE 0x00001000u
#define NS_QFS_ROM_PAGES (NS_QFS_ROM_SIZE / NS_QFS_ROM_PAGE)
#define NS_QFS_ROM_MIN_PAGES (0x00200000u / NS_QFS_ROM_PAGE)
#define NS_QFS_SCAN_BYTES 0x600u
#define NS_QFS_LIVE_ENTRY 0x00f18640u

enum NsQfsRomResult {
    NS_QFS_ROM_OK, NS_QFS_ROM_NO_EXTENT, NS_QFS_ROM_SHORT_EXTENT,
    NS_QFS_ROM_MULTIPLE_RUNS, NS_QFS_ROM_NO_ENTRY,
    NS_QFS_ROM_AMBIGUOUS_ENTRY, NS_QFS_ROM_NO_SCHEDULER,
    NS_QFS_ROM_AMBIGUOUS_SCHEDULER, NS_QFS_ROM_RELOCATION_OVERFLOW,
    NS_QFS_ROM_TRANSLATION_UNSTABLE, NS_QFS_ROM_PAGE_NONCONTIGUOUS,
    NS_QFS_ROM_PAGE_READ, NS_QFS_ROM_PAGE_SHORT
};

typedef int (*NsQfsTranslate)(void *, uint32_t, uint64_t *);
typedef int (*NsQfsRead)(void *, uint32_t, uint8_t *, size_t *);
typedef int (*NsQfsReadWord)(void *, uint32_t, uint32_t *);

struct NsQfsInventoryFailure {
    uint32_t vaddr;
    uint64_t phys_first, phys_last;
    unsigned valid;
};

typedef int (*NsQfsProbeVRead)(void *, uint32_t, size_t, size_t *);
typedef unsigned (*NsQfsProbeHRead)(void *, uint64_t, size_t, size_t *);

struct NsQfsReadFailureProbe {
    int vaddr1_ok;
    size_t vaddr1_len, hw1_len, hwpage_len;
    unsigned hw1_result, hwpage_result;
};

static inline void ns_qfs_probe_read_failure(void *opaque,
    NsQfsProbeVRead vread, NsQfsProbeHRead hread,
    const struct NsQfsInventoryFailure *failure,
    struct NsQfsReadFailureProbe *result)
{
    result->vaddr1_ok = vread(opaque, failure->vaddr, 1, &result->vaddr1_len);
    result->hw1_result = hread(opaque, failure->phys_first, 1, &result->hw1_len);
    result->hwpage_result = hread(opaque, failure->phys_first, NS_QFS_ROM_PAGE,
                                  &result->hwpage_len);
}

enum NsQfsLiveResult {
    NS_QFS_LIVE_OK, NS_QFS_LIVE_UNAVAILABLE, NS_QFS_LIVE_REJECT
};

enum NsQfsLiveSeam {
    NS_QFS_SEAM_ENTRY, NS_QFS_SEAM_DECISION, NS_QFS_SEAM_FAST_PATH,
    NS_QFS_SEAM_FULL_PATH, NS_QFS_SEAM_CB, NS_QFS_SEAM_MTSRR0,
    NS_QFS_SEAM_MTSRR1, NS_QFS_SEAM_RFI
};

struct NsQfsRomPlan {
    uint32_t extent_start, extent_pages, raw_entry, raw_decision;
    uint32_t live_decision, live_fast, live_full, live_cb, live_cb_after;
    uint32_t live_mtsrr0, live_mtsrr1, live_rfi, cb_offset, hash;
    uint32_t entry_words[7], decision_words[4];
    uint32_t fast_word, full_word, cb_load_word, cb_after_word;
    uint32_t mtsrr0_word, mtsrr1_word, rfi_word;
    int64_t copy_delta;
    unsigned entry_matches, scheduler_matches;
};

/* Translation, not a failed memory read, defines a hole.  In particular the
 * QEMU API leaves the byte-array contents unspecified when a vaddr read fails. */
static inline enum NsQfsRomResult ns_qfs_inventory(void *opaque,
    NsQfsTranslate translate, NsQfsRead read, uint8_t *rom, uint8_t *readable,
    unsigned *failed_page, struct NsQfsInventoryFailure *read_failure)
{
    uint64_t previous_end = 0;
    int previous_mapped = 0;
    for (unsigned i = 0; i < NS_QFS_ROM_PAGES; ++i) {
        const uint32_t a = NS_QFS_ROM_BASE + i * NS_QFS_ROM_PAGE;
        uint64_t p0, pe, p0_again, pe_again;
        int t0 = translate(opaque, a, &p0);
        int te = translate(opaque, a + NS_QFS_ROM_PAGE - 1u, &pe);
        int t0a = translate(opaque, a, &p0_again);
        int tea = translate(opaque, a + NS_QFS_ROM_PAGE - 1u, &pe_again);
        if (t0 != t0a || te != tea ||
            (t0 && (p0 != p0_again || !te || pe != pe_again))) {
            *failed_page = i; return NS_QFS_ROM_TRANSLATION_UNSTABLE;
        }
        if (!t0 && !te) { previous_mapped = 0; continue; }
        if (!t0 || !te || p0 > UINT64_MAX - (NS_QFS_ROM_PAGE - 1u) ||
            pe != p0 + NS_QFS_ROM_PAGE - 1u) {
            *failed_page = i; return NS_QFS_ROM_PAGE_NONCONTIGUOUS;
        }
        size_t n = 0;
        if (!read(opaque, a, rom + i * NS_QFS_ROM_PAGE, &n)) {
            /* Do not inspect n here: it is undefined on a failed QEMU read. */
            if (read_failure && !read_failure->valid) {
                read_failure->vaddr = a;
                read_failure->phys_first = p0;
                read_failure->phys_last = pe;
                read_failure->valid = 1;
            }
            *failed_page = i; return NS_QFS_ROM_PAGE_READ;
        }
        if (n != NS_QFS_ROM_PAGE) {
            *failed_page = i; return NS_QFS_ROM_PAGE_SHORT;
        }
        uint64_t p0_post, pe_post;
        if (!translate(opaque, a, &p0_post) ||
            !translate(opaque, a + NS_QFS_ROM_PAGE - 1u, &pe_post) ||
            p0_post != p0 || pe_post != pe) {
            *failed_page = i; return NS_QFS_ROM_TRANSLATION_UNSTABLE;
        }
        if (previous_mapped &&
            (previous_end == UINT64_MAX || p0 != previous_end + 1u)) {
            *failed_page = i; return NS_QFS_ROM_PAGE_NONCONTIGUOUS;
        }
        readable[i] = 1;
        previous_end = pe; previous_mapped = 1;
    }
    return NS_QFS_ROM_OK;
}

static inline enum NsQfsLiveResult ns_qfs_verify_live_words(void *opaque,
    NsQfsReadWord read_word, uint32_t base, const uint32_t *rel,
    const uint32_t *expected, unsigned count, unsigned *failed_index)
{
    for (unsigned i = 0; i < count; ++i) {
        uint32_t actual;
        const uint64_t address = (uint64_t)base + rel[i];
        if (address > UINT32_MAX ||
            !read_word(opaque, (uint32_t)address, &actual)) {
            *failed_index = i; return NS_QFS_LIVE_UNAVAILABLE;
        }
        if (actual != expected[i]) {
            *failed_index = i; return NS_QFS_LIVE_REJECT;
        }
    }
    return NS_QFS_LIVE_OK;
}

/* This dispatcher is the live authority contract used by the plugin callback,
 * not a test-only catalogue.  It keeps the exact seam and its verdict reason
 * coupled so swapping a boundary cannot retain a plausible generic result. */
static inline enum NsQfsLiveResult ns_qfs_verify_seam(void *opaque,
    NsQfsReadWord read_word, const struct NsQfsRomPlan *p,
    enum NsQfsLiveSeam seam, uint32_t base, const char **reason,
    unsigned *failed_index)
{
    static const uint32_t entry_rel[] =
        { 0, 0x17c, 0x180, 0x188, 0x1c0, 0x5e8, 0x5ec };
    static const uint32_t decision_rel[] = { 0, 4, 8, 12 };
    static const uint32_t cb_rel[] = { 0, 4 };
    static const uint32_t one_rel[] = { 0 };
    const uint32_t *rel = one_rel, *expected = NULL;
    uint32_t local[2]; unsigned count = 1;
    const char *read_reason = NULL, *mismatch_reason = NULL;
    switch (seam) {
    case NS_QFS_SEAM_ENTRY:
        rel = entry_rel; expected = p->entry_words; count = 7;
        read_reason = "live-entry-read"; mismatch_reason = "live-entry-content"; break;
    case NS_QFS_SEAM_DECISION:
        rel = decision_rel; expected = p->decision_words; count = 4;
        read_reason = "decision-quartet-read"; mismatch_reason = "decision-quartet"; break;
    case NS_QFS_SEAM_FAST_PATH:
        local[0] = p->fast_word; expected = local;
        read_reason = "fast-path-word-read"; mismatch_reason = "fast-path-word"; break;
    case NS_QFS_SEAM_FULL_PATH:
        local[0] = p->full_word; expected = local;
        read_reason = "full-path-word-read"; mismatch_reason = "full-path-word"; break;
    case NS_QFS_SEAM_CB:
        local[0] = p->cb_load_word; local[1] = p->cb_after_word;
        rel = cb_rel; expected = local; count = 2;
        read_reason = "cb-boundary-read"; mismatch_reason = "cb-boundary-word"; break;
    case NS_QFS_SEAM_MTSRR0:
        local[0] = p->mtsrr0_word; expected = local;
        read_reason = "mtsrr0-word-read"; mismatch_reason = "mtsrr0-word"; break;
    case NS_QFS_SEAM_MTSRR1:
        local[0] = p->mtsrr1_word; expected = local;
        read_reason = "mtsrr1-word-read"; mismatch_reason = "mtsrr1-word"; break;
    case NS_QFS_SEAM_RFI:
        local[0] = p->rfi_word; expected = local;
        read_reason = "rfi-word-read"; mismatch_reason = "rfi-word"; break;
    default:
        *reason = "invalid-live-seam"; return NS_QFS_LIVE_REJECT;
    }
    const enum NsQfsLiveResult result = ns_qfs_verify_live_words(opaque,
        read_word, base, rel, expected, count, failed_index);
    *reason = result == NS_QFS_LIVE_UNAVAILABLE ? read_reason :
              result == NS_QFS_LIVE_REJECT ? mismatch_reason : NULL;
    return result;
}

static inline uint32_t ns_qfs_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

static inline uint32_t ns_qfs_bc_target(uint32_t pc, uint32_t word)
{
    const int32_t disp = (int16_t)(word & 0xfffcu);
    return (word & 2u) ? (uint32_t)disp : pc + (uint32_t)disp;
}

static inline enum NsQfsRomResult ns_qfs_extent(const uint8_t *readable,
                                                 struct NsQfsRomPlan *p)
{
    unsigned first = NS_QFS_ROM_PAGES, count = 0, runs = 0;
    int in_run = 0;
    for (unsigned i = 0; i < NS_QFS_ROM_PAGES; ++i) {
        if (readable[i]) {
            if (!in_run) { ++runs; in_run = 1; if (first == NS_QFS_ROM_PAGES) first = i; }
            ++count;
        } else in_run = 0;
    }
    if (!runs) return NS_QFS_ROM_NO_EXTENT;
    if (runs != 1) return NS_QFS_ROM_MULTIPLE_RUNS;
    if (count < NS_QFS_ROM_MIN_PAGES) return NS_QFS_ROM_SHORT_EXTENT;
    p->extent_start = NS_QFS_ROM_BASE + first * NS_QFS_ROM_PAGE;
    p->extent_pages = count;
    return NS_QFS_ROM_OK;
}

static inline int ns_qfs_relocate(uint32_t raw, int64_t delta, uint32_t *live)
{
    const int64_t v = (int64_t)(uint64_t)raw + delta;
    if (v < 0 || v > UINT32_MAX) return 0;
    *live = (uint32_t)v; return 1;
}

static inline int ns_qfs_relocate_add(uint32_t raw, uint32_t add,
                                      int64_t delta, uint32_t *live)
{
    const int64_t v = (int64_t)(uint64_t)raw + (int64_t)add + delta;
    if (v < 0 || v > UINT32_MAX) return 0;
    *live = (uint32_t)v; return 1;
}

static inline enum NsQfsRomResult ns_qfs_scan_rom(const uint8_t *rom,
                                                   const uint8_t *readable,
                                                   struct NsQfsRomPlan *p)
{
    enum NsQfsRomResult er = ns_qfs_extent(readable, p);
    if (er != NS_QFS_ROM_OK) return er;
    const uint32_t first = p->extent_start - NS_QFS_ROM_BASE;
    const uint32_t end = first + p->extent_pages * NS_QFS_ROM_PAGE;
    static const struct { uint32_t rel, word; } entry_sig[] = {
        {0x000u, 0x7d084378u}, {0x17cu, 0x38600000u},
        {0x180u, 0x48000008u}, {0x188u, 0x7d1042a6u},
        {0x1c0u, 0x4bffa4b0u}, {0x5e8u, 0x4800acf5u},
        {0x5ecu, 0x4bfffb90u}
    };
    for (uint32_t off = first; off + 0x5f0u <= end; off += 4u) {
        unsigned i;
        for (i = 0; i < sizeof(entry_sig) / sizeof(entry_sig[0]); ++i)
            if (ns_qfs_be32(rom + off + entry_sig[i].rel) != entry_sig[i].word) break;
        if (i == sizeof(entry_sig) / sizeof(entry_sig[0])) {
            ++p->entry_matches; p->raw_entry = NS_QFS_ROM_BASE + off;
        }
    }
    if (!p->entry_matches) return NS_QFS_ROM_NO_ENTRY;
    if (p->entry_matches != 1) return NS_QFS_ROM_AMBIGUOUS_ENTRY;
    for (unsigned i = 0; i < sizeof(entry_sig) / sizeof(entry_sig[0]); ++i)
        p->entry_words[i] = entry_sig[i].word;
    p->copy_delta = (int64_t)NS_QFS_LIVE_ENTRY - (int64_t)p->raw_entry;

    uint32_t raw_full = 0, raw_cb = 0, raw_srr0 = 0, raw_srr1 = 0, raw_rfi = 0;
    for (uint32_t off = first; off + NS_QFS_SCAN_BYTES <= end; off += 4u) {
        const uint32_t pc = NS_QFS_ROM_BASE + off;
        if (ns_qfs_be32(rom + off) != 0x7d9ef800u ||
            ns_qfs_be32(rom + off + 4u) != 0x572806f7u) continue;
        const uint32_t b0 = ns_qfs_be32(rom + off + 8u);
        const uint32_t b1 = ns_qfs_be32(rom + off + 12u);
        if ((b0 >> 26) != 16u || (b1 >> 26) != 16u) continue;
        const uint32_t full0 = ns_qfs_bc_target(pc + 8u, b0);
        const uint32_t full1 = ns_qfs_bc_target(pc + 12u, b1);
        if (full0 != full1 || full0 <= pc || full0 >= pc + NS_QFS_SCAN_BYTES) continue;
        uint32_t cb = 0, s0 = 0, s1 = 0, rf = 0, cboff = 0;
        unsigned cbn = 0, sn = 0, rn = 0;
        for (uint32_t rel = 0; rel < NS_QFS_SCAN_BYTES; rel += 4u) {
            const uint32_t w = ns_qfs_be32(rom + off + rel);
            if ((w & 0xffff0000u) == 0x80de0000u && pc + rel >= full0)
                { ++cbn; cb = pc + rel; cboff = w & 0xffffu; }
            if (w == 0x7d5a03a6u && rel + 4u < NS_QFS_SCAN_BYTES &&
                ns_qfs_be32(rom + off + rel + 4u) == 0x7d7b03a6u)
                { ++sn; s0 = pc + rel; s1 = pc + rel + 4u; }
            if (w == 0x4c000064u) { ++rn; rf = pc + rel; }
        }
        if (cbn != 1 || sn != 1 || rn != 1 || !(s0 < s1 && s1 < rf)) continue;
        ++p->scheduler_matches; p->raw_decision = pc; raw_full = full0;
        raw_cb = cb; raw_srr0 = s0; raw_srr1 = s1; raw_rfi = rf; p->cb_offset = cboff;
        uint32_t h = 2166136261u;
        for (uint32_t rel = 0; rel < NS_QFS_SCAN_BYTES; ++rel)
            h = (h ^ rom[off + rel]) * 16777619u;
        p->hash = h;
    }
    if (!p->scheduler_matches) return NS_QFS_ROM_NO_SCHEDULER;
    if (p->scheduler_matches != 1) return NS_QFS_ROM_AMBIGUOUS_SCHEDULER;
    p->fast_word = ns_qfs_be32(rom + (p->raw_decision - NS_QFS_ROM_BASE) + 0x10u);
    p->full_word = ns_qfs_be32(rom + (raw_full - NS_QFS_ROM_BASE));
    for (unsigned i = 0; i < 4; ++i)
        p->decision_words[i] = ns_qfs_be32(rom +
            (p->raw_decision - NS_QFS_ROM_BASE) + i * 4u);
    p->cb_load_word = ns_qfs_be32(rom + (raw_cb - NS_QFS_ROM_BASE));
    p->cb_after_word = ns_qfs_be32(rom + (raw_cb - NS_QFS_ROM_BASE) + 4u);
    p->mtsrr0_word = ns_qfs_be32(rom + (raw_srr0 - NS_QFS_ROM_BASE));
    p->mtsrr1_word = ns_qfs_be32(rom + (raw_srr1 - NS_QFS_ROM_BASE));
    p->rfi_word = ns_qfs_be32(rom + (raw_rfi - NS_QFS_ROM_BASE));
    if (!ns_qfs_relocate(p->raw_decision, p->copy_delta, &p->live_decision) ||
        !ns_qfs_relocate_add(p->raw_decision, 0x10u, p->copy_delta, &p->live_fast) ||
        !ns_qfs_relocate(raw_full, p->copy_delta, &p->live_full) ||
        !ns_qfs_relocate(raw_cb, p->copy_delta, &p->live_cb) ||
        !ns_qfs_relocate_add(raw_cb, 4u, p->copy_delta, &p->live_cb_after) ||
        !ns_qfs_relocate(raw_srr0, p->copy_delta, &p->live_mtsrr0) ||
        !ns_qfs_relocate(raw_srr1, p->copy_delta, &p->live_mtsrr1) ||
        !ns_qfs_relocate(raw_rfi, p->copy_delta, &p->live_rfi))
        return NS_QFS_ROM_RELOCATION_OVERFLOW;
    return NS_QFS_ROM_OK;
}

#endif
