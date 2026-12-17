#define UNCLASSIC_HOST_TEST 1
#define UNCLASSIC_V3_HOST_TEST 1

#include "store_clone.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

static size_t append_wire_item(uint8_t *dst, const char *aid, const char *fid,
                               const char *tit, uint8_t caps, const uint8_t creator[4],
                               uint8_t installed, uint8_t icon_fill)
{
    size_t off = 0u;
    size_t alen = strlen(aid);
    size_t flen = strlen(fid);
    size_t tlen = strlen(tit);
    dst[off++] = (uint8_t)alen;
    dst[off++] = (uint8_t)flen;
    dst[off++] = (uint8_t)tlen;
    dst[off++] = caps;
    memcpy(dst + off, creator, 4u);
    off += 4u;
    dst[off++] = installed;
    memcpy(dst + off, aid, alen);
    off += alen;
    memcpy(dst + off, fid, flen);
    off += flen;
    memcpy(dst + off, tit, tlen);
    off += tlen;
    memset(dst + off, icon_fill, UC_CLONE_ICON_SUITE_BYTES);
    off += UC_CLONE_ICON_SUITE_BYTES;
    return off;
}

int main(void)
{
    /* 1. v2 'UPrf' builder preserves caps=0, caps=1 (browser), caps=2 (document)
     *    and rejects invalid/unsupported capability bitmasks. */
    const uint8_t valid_caps[3] = {0u, UC_PROF_CAP_BROWSER, UC_PROF_CAP_DOCUMENT};
    for (size_t i = 0; i < 3u; ++i) {
        uint8_t rec[128];
        size_t rlen = uc_build_v2_profile(rec, sizeof rec, valid_caps[i],
                                          "org.gnome.calculator", "Calculator");
        assert(rlen > 4u);
        ParsedProfile prof;
        assert(parseAppProfile(0x55303030u /* 'U000' */, rec, rlen, &prof) == 1);
        assert(prof.version == 2);
        assert(prof.caps == valid_caps[i]);
        assert(strcmp(prof.app_id, "org.gnome.calculator") == 0);
        assert(strcmp(prof.title, "Calculator") == 0);
    }
    const uint8_t bad_caps[3] = {
        (uint8_t)(UC_PROF_CAP_BROWSER | UC_PROF_CAP_DOCUMENT),
        0x04u,
        0xFFu
    };
    for (size_t i = 0; i < 3u; ++i) {
        uint8_t rec[128];
        assert(uc_build_v2_profile(rec, sizeof rec, bad_caps[i],
                                   "org.gnome.calculator", "Calculator") == 0u);
    }

    /* 2. BNDL + FREF encoding matches Classic Desktop DB layout. */
    const uint8_t creator[4] = {'U', '0', '0', '1'};
    uint8_t bndl[28];
    assert(uc_build_bndl_resource(bndl, sizeof bndl, creator) == 28u);
    assert(memcmp(bndl + 0u, "U001", 4u) == 0);
    assert(memcmp(bndl + 8u, "FREF", 4u) == 0);
    assert(memcmp(bndl + 18u, "ICN#", 4u) == 0);
    uint8_t fref[7];
    assert(uc_build_fref_resource(fref, sizeof fref) == 7u);
    assert(memcmp(fref, "APPL\0\0\0", 7u) == 0);
    uint8_t fref_doc[7], doc_bndl[32];
    assert(uc_build_fref_any_doc_resource(fref_doc, sizeof fref_doc) == 7u);
    assert(memcmp(fref_doc, "****\0\0\0", 7u) == 0);
    assert(uc_build_doc_bndl_resource(doc_bndl, 31u, creator) == 0u);
    assert(uc_build_doc_bndl_resource(doc_bndl, sizeof doc_bndl, creator) == 32u);
    assert(memcmp(doc_bndl + 8u, "FREF", 4u) == 0);
    assert(doc_bndl[13] == 1u && doc_bndl[17] == 128u && doc_bndl[21] == 129u);

    /* 3. List reply & InstallReply wire parsing preserves caps=0, 1, 2 without coercing 0. */
    uint8_t wire[8192];
    size_t off = 0u;
    uc3_put_be16(wire + off, 3u);
    off += 2u;
    off += append_wire_item(wire + off, "org.gnome.calculator", "org.gnome.Calculator",
                            "Calculator", 0u, creator, 1u, 0xA5u);
    off += append_wire_item(wire + off, "org.mozilla.firefox", "org.mozilla.firefox",
                            "Firefox", UC_PROF_CAP_BROWSER, creator, 1u, 0xB6u);
    off += append_wire_item(wire + off, "org.geany.geany", "org.geany.Geany",
                            "Geany", UC_PROF_CAP_DOCUMENT, creator, 0u, 0xC7u);

    UcCatalogItem parsed[4];
    size_t count = 0u;
    assert(uc_parse_list_reply(wire, off, parsed, 4u, &count) == 1);
    assert(count == 3u);
    assert(parsed[0].caps == 0u);
    assert(parsed[1].caps == UC_PROF_CAP_BROWSER);
    assert(parsed[2].caps == UC_PROF_CAP_DOCUMENT);
    assert(parsed[0].icon_suite[0] == 0xA5u && parsed[0].icon_suite[1599] == 0xA5u);

    for (size_t i = 0; i < 3u; ++i) {
        uint8_t uprf[128];
        size_t ulen = uc_build_catalog_profile(uprf, sizeof uprf, &parsed[i]);
        assert(ulen > 4u);
        ParsedProfile prof;
        assert(parseAppProfile(0x55303031u, uprf, ulen, &prof) == 1);
        assert(prof.caps == valid_caps[i]);
    }

    /* Wire item carrying invalid caps bitmask is rejected cleanly. */
    uint8_t bad_wire[2048];
    size_t bad_len = append_wire_item(bad_wire, "org.bad.app", "org.bad.App",
                                      "BadApp", 0x03u, creator, 1u, 0x11u);
    size_t bad_off = 0u;
    UcCatalogItem bad_item;
    assert(uc_parse_catalog_item(bad_wire, bad_len, &bad_off, &bad_item) == 0);
    bad_item = parsed[0];
    bad_item.caps = 0x04u;
    uint8_t bad_uprf[128];
    assert(uc_build_catalog_profile(bad_uprf, sizeof bad_uprf, &bad_item) == 0u);

    /* InstallReply roundtrip with caps=0. */
    uint8_t ireply[2048];
    ireply[0] = 1u;
    size_t ilen = 1u + append_wire_item(ireply + 1u, "org.gnome.calculator", "org.gnome.Calculator",
                                        "Calculator", 0u, creator, 1u, 0xA5u);
    UcCatalogItem one;
    assert(uc_parse_install_reply(ireply, ilen, &one, NULL, 0u) == 1);
    assert(strcmp(one.title, "Calculator") == 0 && one.caps == 0u);

    uint8_t err_reply[] = {0u, 0u, 6u, 'd', 'e', 'n', 'i', 'e', 'd'};
    char emsg[32];
    assert(uc_parse_install_reply(err_reply, sizeof err_reply, &one, emsg, sizeof emsg) == 0);
    assert(strcmp(emsg, "denied") == 0);

    /* 4. 64-item catalog capacity: 65 wire items cap cleanly at UC_CLONE_MAX_ITEMS (64). */
    const size_t total_wire_items = 65u;
    const size_t big_cap = 2u + total_wire_items * (9u + 32u + 32u + 16u + UC_CLONE_ICON_SUITE_BYTES);
    uint8_t *big_wire = (uint8_t *)malloc(big_cap);
    UcCatalogItem *big_items = (UcCatalogItem *)calloc(total_wire_items, sizeof(UcCatalogItem));
    assert(big_wire != NULL && big_items != NULL);
    size_t boff = 0u;
    uc3_put_be16(big_wire + boff, (uint16_t)total_wire_items);
    boff += 2u;
    for (size_t i = 0; i < total_wire_items; ++i) {
        char aid[32], fid[32], tit[16];
        snprintf(aid, sizeof aid, "org.test.app%02u", (unsigned)i);
        snprintf(fid, sizeof fid, "org.test.App%02u", (unsigned)i);
        snprintf(tit, sizeof tit, "App %02u", (unsigned)i);
        uint8_t item_caps = valid_caps[i % 3u];
        boff += append_wire_item(big_wire + boff, aid, fid, tit, item_caps, creator,
                                 (uint8_t)(i & 1u), (uint8_t)(0x20u + i));
    }
    size_t big_count = 0u;
    assert(uc_parse_list_reply(big_wire, boff, big_items, total_wire_items, &big_count) == 1);
    assert(big_count == UC_CLONE_MAX_ITEMS && UC_CLONE_MAX_ITEMS == 64u);
    assert(strcmp(big_items[0].title, "App 00") == 0 && big_items[0].caps == 0u);
    assert(strcmp(big_items[63].title, "App 63") == 0 && big_items[63].caps == 0u);
    free(big_items);
    free(big_wire);

    /* 5. Software Center scrolling, details formatting, word wrapping, and shortcut matching. */
    size_t sel = 12u, scr = 0u;
    uc_clamp_selection_and_scroll(10u, 6u, &sel, &scr);
    assert(sel == 9u && scr == 4u);
    sel = 2u;
    uc_clamp_selection_and_scroll(10u, 6u, &sel, &scr);
    assert(sel == 2u && scr == 2u);
    scr = 99u;
    uc_clamp_scroll(10u, 6u, &scr);
    assert(scr == 4u);
    uc_clamp_selection_and_scroll(0u, 6u, &sel, &scr);
    assert(sel == 0u && scr == 0u);

    assert(strcmp(uc_caps_label(UC_PROF_CAP_BROWSER), "Browser") == 0);
    assert(strcmp(uc_caps_label(UC_PROF_CAP_DOCUMENT), "Document app") == 0);
    assert(strcmp(uc_caps_label(0u), "Utility") == 0);

    char summary[384];
    uc_format_item_summary(&parsed[1], summary, sizeof summary);
    assert(strstr(summary, "org.mozilla.firefox") != NULL);
    assert(strstr(summary, "Browser") != NULL);

    UcCatalogItem long_doc;
    memset(&long_doc, 0, sizeof long_doc);
    snprintf(long_doc.app_id, sizeof long_doc.app_id, "libreoffice");
    snprintf(long_doc.flatpak_id, sizeof long_doc.flatpak_id, "org.libreoffice.LibreOffice");
    snprintf(long_doc.title, sizeof long_doc.title, "LibreOffice");
    long_doc.caps = UC_PROF_CAP_DOCUMENT;
    long_doc.installed = 0u;
    uc_format_item_summary(&long_doc, summary, sizeof summary);
    char wrap_buf[96];
    const char *wp = summary;
    for (int li = 0; li < 4 && wp && *wp; ++li) {
        wp = uc_wrap_next_line(wp, 76u, wrap_buf, sizeof wrap_buf);
    }
    assert(wp && *wp == '\0');
    assert(strstr(summary, "(Document app). Document app:") == NULL);
    assert(strstr(summary, "Supports dragging Mac files onto its icon.") != NULL);

    char line[32];
    const char *rem = uc_wrap_next_line("Hello world from Debian ARM64", 14u, line, sizeof line);
    assert(strcmp(line, "Hello world") == 0);
    rem = uc_wrap_next_line(rem, 14u, line, sizeof line);
    assert(strcmp(line, "from Debian") == 0);
    rem = uc_wrap_next_line(rem, 14u, line, sizeof line);
    assert(strcmp(line, "ARM64") == 0 && *rem == '\0');

    const unsigned char calc_pstr[] = "\x0a" "Calculator";
    const unsigned char wrong_pstr[] = "\x07" "Firefox";
    uint32_t u001 = 0x55303031u;
    assert(uc_shortcut_matches_item(0x4150504Cu, u001, calc_pstr, &parsed[0]) == 1);
    assert(uc_shortcut_matches_item(0x54455854u, u001, calc_pstr, &parsed[0]) == 0);
    assert(uc_shortcut_matches_item(0x4150504Cu, 0x55303032u, calc_pstr, &parsed[0]) == 0);
    assert(uc_shortcut_matches_item(0x4150504Cu, u001, wrong_pstr, &parsed[0]) == 0);

    puts("test_store_clone OK");
    return 0;
}
