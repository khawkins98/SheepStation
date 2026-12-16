#define UNCLASSIC_HOST_TEST 1
#define UNCLASSIC_V3_HOST_TEST 1

#include "store_clone.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    /* 1. v2 'UPrf' builder roundtrips cleanly through profile.h::parseAppProfile. */
    uint8_t rec[128];
    size_t rlen = uc_build_v2_profile(rec, sizeof rec, UC_PROF_CAP_DOCUMENT | UC_PROF_CAP_VOLUME_SHARE,
                                      "org.gnome.calculator", "Calculator");
    assert(rlen > 4u);
    ParsedProfile prof;
    assert(parseAppProfile(0x55303030u /* 'U000' */, rec, rlen, &prof) == 1);
    assert(prof.version == 2);
    assert(strcmp(prof.app_id, "org.gnome.calculator") == 0);
    assert(strcmp(prof.title, "Calculator") == 0);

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
    uint8_t fref_doc[7], doc_bndl[34];
    assert(uc_build_fref_any_doc_resource(fref_doc, sizeof fref_doc) == 7u);
    assert(memcmp(fref_doc, "****\0\0\0", 7u) == 0);
    assert(uc_build_doc_bndl_resource(doc_bndl, sizeof doc_bndl, creator) == 32u);
    assert(memcmp(doc_bndl + 8u, "FREF", 4u) == 0);
    assert(doc_bndl[13] == 1u && doc_bndl[17] == 128u && doc_bndl[21] == 129u);

    /* 3. List reply & InstallReply wire parsing with 1600-byte icon suite. */
    uint8_t wire[2 + 9 + 20 + 20 + 10 + UC_CLONE_ICON_SUITE_BYTES];
    size_t off = 0u;
    uc3_put_be16(wire + off, 1u);
    off += 2u;
    const char *aid = "org.gnome.calculator";
    const char *fid = "org.gnome.Calculator";
    const char *tit = "Calculator";
    wire[off++] = (uint8_t)strlen(aid);
    wire[off++] = (uint8_t)strlen(fid);
    wire[off++] = (uint8_t)strlen(tit);
    wire[off++] = UC_PROF_CAP_DOCUMENT;
    memcpy(wire + off, creator, 4u);
    off += 4u;
    wire[off++] = 1u;
    memcpy(wire + off, aid, strlen(aid));
    off += strlen(aid);
    memcpy(wire + off, fid, strlen(fid));
    off += strlen(fid);
    memcpy(wire + off, tit, strlen(tit));
    off += strlen(tit);
    memset(wire + off, 0xA5, UC_CLONE_ICON_SUITE_BYTES);
    off += UC_CLONE_ICON_SUITE_BYTES;

    UcCatalogItem parsed[4];
    size_t count = 0u;
    assert(uc_parse_list_reply(wire, off, parsed, 4u, &count) == 1);
    assert(count == 1u);
    assert(strcmp(parsed[0].app_id, aid) == 0);
    assert(strcmp(parsed[0].flatpak_id, fid) == 0);
    assert(parsed[0].installed == 1u);
    assert(parsed[0].icon_suite[0] == 0xA5 && parsed[0].icon_suite[1599] == 0xA5);

    uint8_t ireply[1 + sizeof wire];
    ireply[0] = 1u;
    memcpy(ireply + 1, wire + 2, off - 2);
    UcCatalogItem one;
    assert(uc_parse_install_reply(ireply, 1u + off - 2, &one, NULL, 0u) == 1);
    assert(strcmp(one.title, "Calculator") == 0);

    uint8_t err_reply[] = {0u, 0u, 6u, 'd', 'e', 'n', 'i', 'e', 'd'};
    char emsg[32];
    assert(uc_parse_install_reply(err_reply, sizeof err_reply, &one, emsg, sizeof emsg) == 0);
    assert(strcmp(emsg, "denied") == 0);

    puts("test_store_clone OK");
    return 0;
}
