#ifndef UNCLASSIC_STORE_CLONE_H
#define UNCLASSIC_STORE_CLONE_H

#include "profile.h"
#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum { UC_CLONE_ICON_SUITE_BYTES = 256 + 64 + 1024 + 256 }; /* 1600 bytes */

typedef struct {
    char app_id[UC_PROF_MAX_APP_ID + 1];
    char flatpak_id[256];
    char title[UC_PROF_MAX_TITLE + 1];
    uint8_t caps;
    uint8_t creator[4];
    uint8_t installed;
    uint8_t icon_suite[UC_CLONE_ICON_SUITE_BYTES];
} UcCatalogItem;

static inline size_t uc_build_v2_profile(uint8_t *out, size_t out_cap, uint8_t caps,
                                         const char *app_id, const char *title)
{
    if (!out || !app_id || !title || !uc_profile_valid_caps(caps)) return 0;
    size_t id_len = strlen(app_id);
    size_t title_len = strlen(title);
    if (id_len == 0 || id_len > UC_PROF_MAX_APP_ID ||
        title_len == 0 || title_len > UC_PROF_MAX_TITLE) {
        return 0;
    }
    if (!uc3_valid_app_id((const uint8_t *)app_id, id_len)) return 0;
    for (size_t i = 0; i < title_len; i++) {
        if (!uc_profile_valid_title_char((unsigned char)title[i])) return 0;
    }
    size_t total = 4u + id_len + title_len;
    if (out_cap < total) return 0;
    out[0] = '2';
    out[1] = caps;
    out[2] = (uint8_t)id_len;
    memcpy(out + 3u, app_id, id_len);
    out[3u + id_len] = (uint8_t)title_len;
    memcpy(out + 4u + id_len, title, title_len);
    return total;
}

static inline size_t uc_build_bndl_resource(uint8_t *out, size_t out_cap,
                                            const uint8_t creator[4])
{
    if (!out || !creator || out_cap < 28u) return 0;
    memcpy(out + 0u, creator, 4u);
    uc3_put_be16(out + 4u, 0u);  /* signature rsrc ID */
    uc3_put_be16(out + 6u, 1u);  /* 2 resource types (0..1 -> FREF, ICN#) */
    memcpy(out + 8u, "FREF", 4u);
    uc3_put_be16(out + 12u, 0u);
    uc3_put_be16(out + 14u, 0u);
    uc3_put_be16(out + 16u, 128u);
    memcpy(out + 18u, "ICN#", 4u);
    uc3_put_be16(out + 22u, 0u);
    uc3_put_be16(out + 24u, 0u);
    uc3_put_be16(out + 26u, 128u);
    return 28u;
}

static inline size_t uc_build_doc_bndl_resource(uint8_t *out, size_t out_cap,
                                                const uint8_t creator[4])
{
    if (!out || !creator || out_cap < 34u) return 0;
    memcpy(out + 0u, creator, 4u);
    uc3_put_be16(out + 4u, 0u);  /* signature rsrc ID */
    uc3_put_be16(out + 6u, 1u);  /* 2 resource types (0..1 -> FREF, ICN#) */
    memcpy(out + 8u, "FREF", 4u);
    uc3_put_be16(out + 12u, 1u); /* 2 FREFs: APPL (#128) + **** (#129) */
    uc3_put_be16(out + 14u, 0u);
    uc3_put_be16(out + 16u, 128u);
    uc3_put_be16(out + 18u, 1u);
    uc3_put_be16(out + 20u, 129u);
    memcpy(out + 22u, "ICN#", 4u);
    uc3_put_be16(out + 26u, 0u);
    uc3_put_be16(out + 28u, 0u);
    uc3_put_be16(out + 30u, 128u);
    return 32u;
}

static inline size_t uc_build_fref_resource(uint8_t *out, size_t out_cap)
{
    if (!out || out_cap < 7u) return 0;
    memcpy(out, "APPL\0\0\0", 7u);
    return 7u;
}

static inline size_t uc_build_fref_any_doc_resource(uint8_t *out, size_t out_cap)
{
    if (!out || out_cap < 7u) return 0;
    memcpy(out, "****\0\0\0", 7u);
    return 7u;
}

static inline int uc_valid_hfs_title(const char *t, size_t len)
{
    if (!t || len == 0u || len > UC_PROF_MAX_TITLE || t[0] == '.') return 0;
    for (size_t i = 0u; i < len; ++i) {
        unsigned char c = (unsigned char)t[i];
        if (c < 0x20u || c > 0x7Eu || c == ':') return 0;
    }
    return 1;
}

static inline int uc_valid_creator(const uint8_t c[4])
{
    for (size_t i = 0u; i < 4u; ++i) {
        if (!((c[i] >= '0' && c[i] <= '9') || (c[i] >= 'A' && c[i] <= 'Z') ||
              (c[i] >= 'a' && c[i] <= 'z'))) {
            return 0;
        }
    }
    return c[0] == 'U' || c[0] == 'u';
}

static inline int uc_parse_catalog_item(const uint8_t *buf, size_t len,
                                        size_t *inout_off, UcCatalogItem *item)
{
    if (!buf || !inout_off || !item) return 0;
    size_t off = *inout_off;
    if (len < off || len - off < 9u) return 0;
    uint8_t app_len = buf[off + 0u];
    uint8_t fp_len = buf[off + 1u];
    uint8_t title_len = buf[off + 2u];
    uint8_t caps = buf[off + 3u];
    if (app_len == 0u || app_len > UC_PROF_MAX_APP_ID || title_len > UC_PROF_MAX_TITLE) {
        return 0;
    }
    size_t need = 9u + (size_t)app_len + (size_t)fp_len + (size_t)title_len +
                  (size_t)UC_CLONE_ICON_SUITE_BYTES;
    if (len - off < need) return 0;

    memset(item, 0, sizeof *item);
    item->caps = caps;
    memcpy(item->creator, buf + off + 4u, 4u);
    item->installed = buf[off + 8u] ? 1u : 0u;
    size_t p = off + 9u;
    memcpy(item->app_id, buf + p, app_len);
    item->app_id[app_len] = '\0';
    p += app_len;
    if (fp_len > 0u) {
        memcpy(item->flatpak_id, buf + p, fp_len);
        item->flatpak_id[fp_len] = '\0';
        p += fp_len;
    }
    if (title_len > 0u) {
        memcpy(item->title, buf + p, title_len);
        item->title[title_len] = '\0';
        p += title_len;
    }
    memcpy(item->icon_suite, buf + p, UC_CLONE_ICON_SUITE_BYTES);
    p += UC_CLONE_ICON_SUITE_BYTES;
    *inout_off = p;
    if (title_len > 0u && !uc_valid_hfs_title(item->title, title_len)) return 0;
    return uc3_valid_app_id((const uint8_t *)item->app_id, app_len);
}

static inline int uc_parse_list_reply(const uint8_t *buf, size_t len, UcCatalogItem *items,
                                      size_t max_items, size_t *out_count)
{
    if (!buf || len < 2u || !out_count) return 0;
    uint16_t total = uc3_get_be16(buf);
    size_t off = 2u;
    size_t parsed = 0u;
    for (uint16_t i = 0; i < total && parsed < max_items; i++) {
        if (!uc_parse_catalog_item(buf, len, &off, &items[parsed])) break;
        parsed++;
    }
    *out_count = parsed;
    return parsed > 0u || total == 0u;
}

static inline int uc_parse_install_reply(const uint8_t *buf, size_t len, UcCatalogItem *out_item,
                                         char *err_msg, size_t err_cap)
{
    if (!buf || len < 1u) return 0;
    if (buf[0] == 1u) {
        size_t off = 1u;
        return out_item && uc_parse_catalog_item(buf, len, &off, out_item);
    }
    if (err_msg && err_cap > 0u) {
        err_msg[0] = '\0';
        if (len >= 3u) {
            uint16_t elen = uc3_get_be16(buf + 1u);
            size_t avail = len - 3u;
            size_t take = (size_t)elen < avail ? (size_t)elen : avail;
            if (take >= err_cap) take = err_cap - 1u;
            memcpy(err_msg, buf + 3u, take);
            err_msg[take] = '\0';
        }
    }
    return 0;
}

#ifndef UNCLASSIC_HOST_TEST
#include <Files.h>
#include <Processes.h>
#include <Resources.h>

static inline int uc_copy_fork(short src_ref, short dst_ref)
{
    uint8_t buf[16384];
    long count = 0;
    if (GetEOF(src_ref, &count) != noErr) return 0;
    if (SetEOF(dst_ref, 0) != noErr) return 0;
    long rem = count;
    while (rem > 0) {
        long chunk = rem > (long)sizeof buf ? (long)sizeof buf : rem;
        long r = chunk;
        OSErr err = FSRead(src_ref, &r, buf);
        if (err != noErr && err != eofErr) return 0;
        if (r <= 0) break;
        long w = r;
        if (FSWrite(dst_ref, &w, buf) != noErr || w != r) return 0;
        rem -= r;
    }
    return 1;
}

static inline void uc_set_1res(ResType rtype, short rid, const void *data, size_t len)
{
    Handle old = Get1Resource(rtype, rid);
    if (old) {
        RemoveResource(old);
        DisposeHandle(old);
    }
    Handle h = NewHandle((Size)len);
    if (!h) return;
    HLock(h);
    memcpy(*h, data, len);
    HUnlock(h);
    AddResource(h, rtype, rid, (ConstStringPtr)"\p");
    if (ResError() == noErr) {
        WriteResource(h);
    } else {
        DisposeHandle(h);
    }
}

static inline void uc_copy_res_type(short src_res, short dst_res, ResType rtype)
{
    UseResFile(src_res);
    short count = Count1Resources(rtype);
    for (short i = 1; i <= count; i++) {
        Handle src_h = Get1IndResource(rtype, i);
        if (!src_h) continue;
        if (!*src_h) LoadResource(src_h);
        if (!*src_h) continue;
        short rid = 0;
        ResType found = 0;
        Str255 name;
        GetResInfo(src_h, &rid, &found, name);
        Size sz = GetHandleSize(src_h);
        if (sz < 0) continue;
        Handle copy = NewHandle(sz);
        if (copy) {
            HLock(src_h);
            HLock(copy);
            memcpy(*copy, *src_h, (size_t)sz);
            HUnlock(src_h);
            UseResFile(dst_res);
            uc_set_1res(rtype, rid, *copy, (size_t)sz);
            HUnlock(copy);
            DisposeHandle(copy);
        }
        UseResFile(src_res);
    }
}

static inline int uc_find_template_spec(FSSpec *out_spec)
{
    ProcessSerialNumber psn = {0, kCurrentProcess};
    ProcessInfoRec info;
    FSSpec app_spec;
    memset(&info, 0, sizeof info);
    info.processInfoLength = sizeof info;
    info.processAppSpec = &app_spec;
    if (GetProcessInformation(&psn, &info) != noErr) return 0;
    return FSMakeFSSpec(app_spec.vRefNum, app_spec.parID, (ConstStringPtr)"\pUnclassicApp.bin", out_spec) == noErr;
}

static inline int uc_clone_app_stub(const FSSpec *tmpl_spec, const UcCatalogItem *item,
                                    short dest_vref, long dest_dir)
{
    if (!tmpl_spec || !item) return 0;
    size_t tlen = strlen(item->title);
    if (!uc_valid_hfs_title(item->title, tlen) || !uc_valid_creator(item->creator)) return 0;
    Str255 name_pstr;
    name_pstr[0] = (unsigned char)tlen;
    memcpy(name_pstr + 1, item->title, tlen);

    FSSpec dest_spec;
    OSErr err = FSMakeFSSpec(dest_vref, dest_dir, name_pstr, &dest_spec);
    if (err != noErr && err != fnfErr) return 0;
    if (err == noErr && FSpDelete(&dest_spec) != noErr) return 0;

    OSType creator = ((OSType)item->creator[0] << 24) |
                     ((OSType)item->creator[1] << 16) |
                     ((OSType)item->creator[2] << 8) |
                     ((OSType)item->creator[3]);
    FSpCreateResFile(&dest_spec, creator, 'APPL', smRoman);
    if (ResError() != noErr) return 0;

    FSSpec tmpl = *tmpl_spec;
    short src_df = -1, dst_df = -1;
    int fork_ok = 0;
    if (FSpOpenDF(&tmpl, fsRdPerm, &src_df) == noErr &&
        FSpOpenDF(&dest_spec, fsWrPerm, &dst_df) == noErr) {
        fork_ok = uc_copy_fork(src_df, dst_df);
    }
    if (src_df >= 0) FSClose(src_df);
    if (dst_df >= 0) FSClose(dst_df);
    if (!fork_ok) {
        FSpDelete(&dest_spec);
        return 0;
    }

    short saved_res = CurResFile();
    short src_rf = FSpOpenResFile(&tmpl, fsRdPerm);
    short dst_rf = FSpOpenResFile(&dest_spec, fsRdWrPerm);
    int res_ok = (src_rf != -1 && dst_rf != -1);
    if (res_ok) {
        uc_copy_res_type(src_rf, dst_rf, 'cfrg');
        uc_copy_res_type(src_rf, dst_rf, 'SIZE');
        uc_copy_res_type(src_rf, dst_rf, 'MBAR');
        uc_copy_res_type(src_rf, dst_rf, 'MENU');

        UseResFile(dst_rf);
        uint8_t uprf[128];
        size_t ulen = uc_build_v2_profile(uprf, sizeof uprf, item->caps ? item->caps : UC_PROF_CAP_DOCUMENT,
                                          item->app_id, item->title);
        if (ulen > 0u) uc_set_1res('UPrf', 128, uprf, ulen);

        uint8_t fref[7];
        uc_build_fref_resource(fref, sizeof fref);
        uc_set_1res('FREF', 128, fref, sizeof fref);
        if ((item->caps & UC_PROF_CAP_DOCUMENT) != 0) {
            uint8_t fref_doc[7], doc_bndl[34];
            uc_build_fref_any_doc_resource(fref_doc, sizeof fref_doc);
            uc_set_1res('FREF', 129, fref_doc, sizeof fref_doc);
            size_t blen = uc_build_doc_bndl_resource(doc_bndl, sizeof doc_bndl, item->creator);
            uc_set_1res('BNDL', 128, doc_bndl, blen);
        } else {
            uint8_t bndl[28];
            uc_build_bndl_resource(bndl, sizeof bndl, item->creator);
            uc_set_1res('BNDL', 128, bndl, sizeof bndl);
        }
        uc_set_1res(creator, 0, "\pUnClassic App", 14u);

        const uint8_t *suite = item->icon_suite;
        uc_set_1res('ICN#', 128, suite + 0u, 256u);
        uc_set_1res('ICN#', -16455, suite + 0u, 256u);
        uc_set_1res('ics#', 128, suite + 256u, 64u);
        uc_set_1res('ics#', -16455, suite + 256u, 64u);
        uc_set_1res('icl8', 128, suite + 320u, 1024u);
        uc_set_1res('icl8', -16455, suite + 320u, 1024u);
        uc_set_1res('ics8', 128, suite + 1344u, 256u);
        uc_set_1res('ics8', -16455, suite + 1344u, 256u);
        UpdateResFile(dst_rf);
    }
    if (src_rf != -1) CloseResFile(src_rf);
    if (dst_rf != -1) CloseResFile(dst_rf);
    UseResFile(saved_res);
    if (!res_ok) {
        FSpDelete(&dest_spec);
        return 0;
    }

    FInfo finfo;
    if (FSpGetFInfo(&dest_spec, &finfo) == noErr) {
        finfo.fdType = 'APPL';
        finfo.fdCreator = creator;
        finfo.fdFlags |= fHasBundle | 0x0400; /* kHasBundle | kHasCustomIcon */
        FSpSetFInfo(&dest_spec, &finfo);
    }

    DTPBRec dt;
    memset(&dt, 0, sizeof dt);
    dt.ioVRefNum = dest_spec.vRefNum;
    if (PBDTGetPath(&dt) == noErr) {
        dt.ioNamePtr = dest_spec.name;
        dt.ioDirID = dest_spec.parID;
        dt.ioFileCreator = creator;
        (void)PBDTAddAPPLSync(&dt);
    }
    CInfoPBRec cipb;
    memset(&cipb, 0, sizeof cipb);
    cipb.dirInfo.ioVRefNum = dest_vref;
    cipb.dirInfo.ioDrDirID = dest_dir;
    if (PBGetCatInfoSync(&cipb) == noErr) {
        cipb.dirInfo.ioDrMdDat += 1u;
        cipb.dirInfo.ioDrDirID = dest_dir;
        (void)PBSetCatInfoSync(&cipb);
    }
    FlushVol(NULL, dest_vref);
    return 1;
}

static inline int uc_refresh_app_stub(const FSSpec *tmpl_spec, const FSSpec *target_spec)
{
    FSSpec tmpl = *tmpl_spec;
    FSSpec dst = *target_spec;
    short src_df = -1, dst_df = -1;
    int ok = 0;
    if (FSpOpenDF(&tmpl, fsRdPerm, &src_df) == noErr &&
        FSpOpenDF(&dst, fsRdWrPerm, &dst_df) == noErr) {
        ok = uc_copy_fork(src_df, dst_df);
    }
    if (src_df >= 0) FSClose(src_df);
    if (dst_df >= 0) FSClose(dst_df);
    short saved_res = CurResFile();
    short src_rf = FSpOpenResFile(&tmpl, fsRdPerm);
    short dst_rf = FSpOpenResFile(&dst, fsRdWrPerm);
    if (src_rf != -1 && dst_rf != -1) {
        uc_copy_res_type(src_rf, dst_rf, 'cfrg');
        UpdateResFile(dst_rf);
    }
    if (src_rf != -1) CloseResFile(src_rf);
    if (dst_rf != -1) CloseResFile(dst_rf);
    UseResFile(saved_res);
    return ok;
}
#endif /* !UNCLASSIC_HOST_TEST */
#endif
