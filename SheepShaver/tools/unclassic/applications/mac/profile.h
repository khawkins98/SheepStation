#ifndef UNCLASSIC_APP_PROFILE_H
#define UNCLASSIC_APP_PROFILE_H

#include "../../../../src/include/unclassic_abi_v3.h"
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/*
 * 'UPrf' #128 resource formats:
 *
 * v1 (legacy 6-byte fixed record):
 *   byte 0:      '1' (0x31)
 *   byte 1:      slot ('W','C','M','A','G','R','L','P')
 *   bytes 2..5:  4-byte Creator OSType matching the application bundle
 *
 * v2 (generic self-describing record, up to 100 bytes; no closed slot/creator table):
 *   byte 0:                  '2' (0x32)
 *   byte 1:                  caps bitmask (UC_PROF_CAP_*)
 *   byte 2:                  app_id_len (1..64)
 *   bytes 3..3+app_id_len-1: ASCII app_id (^[a-z0-9][a-z0-9._-]{0,63}$)
 *   byte 3+app_id_len:       title_len (1..31)
 *   next title_len bytes:    ASCII window/menu title (printable 0x20..0x7E)
 *   total length = 4 + app_id_len + title_len
 */
enum {
    UC_PROF_CAP_BROWSER      = 1u << 0,
    UC_PROF_CAP_DOCUMENT     = 1u << 1,
    UC_PROF_CAP_VOLUME_SHARE = 1u << 2,
    UC_PROF_CAP_CALC         = 1u << 3,
    UC_PROF_CAP_VIEWER       = 1u << 4,
    UC_PROF_CAP_GAME         = 1u << 5,
    UC_PROF_CAP_MASK         = 0x3Fu
};

enum {
    UC_PROF_MAX_APP_ID = 64u,
    UC_PROF_MAX_TITLE  = 31u
};

/* Retained for v1 'UPrf' compatibility and store_library tests. */
typedef struct {
    char record[7];
    const char *name;
    const char *app_id;
    uint8_t caps;
} AppProfile;

typedef struct {
    uint8_t version;
    uint8_t caps;
    char legacy_slot;
    char app_id[UC_PROF_MAX_APP_ID + 1];
    char title[UC_PROF_MAX_TITLE + 1];
} ParsedProfile;

static inline const AppProfile *matchProfile(uint32_t creator, const void *record, size_t length)
{
    static const AppProfile profiles[] = {
        {"1WUcWb", "Firefox",    "firefox",            UC_PROF_CAP_BROWSER},
        {"1CUcCa", "Calculator", "galculator",         UC_PROF_CAP_CALC},
        {"1MUcMp", "Mousepad",   "mousepad",           UC_PROF_CAP_DOCUMENT | UC_PROF_CAP_VOLUME_SHARE},
        {"1AUcAw", "AbiWord",    "abiword",            UC_PROF_CAP_DOCUMENT | UC_PROF_CAP_VOLUME_SHARE},
        {"1GUcGn", "Gnumeric",   "gnumeric",           UC_PROF_CAP_DOCUMENT | UC_PROF_CAP_VOLUME_SHARE},
        {"1RUcRi", "Ristretto",  "ristretto",          UC_PROF_CAP_DOCUMENT | UC_PROF_CAP_VOLUME_SHARE | UC_PROF_CAP_VIEWER},
        {"1LUcWr", "Writer",     "libreoffice-writer", UC_PROF_CAP_DOCUMENT | UC_PROF_CAP_VOLUME_SHARE},
        {"1PUc20", "2048",       "gnome-2048",         UC_PROF_CAP_DOCUMENT | UC_PROF_CAP_GAME}
    };
    if (!record || length != 6) return NULL;
    const unsigned char signature[] = {
        (unsigned char)(creator >> 24),
        (unsigned char)(creator >> 16),
        (unsigned char)(creator >> 8),
        (unsigned char)creator
    };
    for (size_t i = 0; i < sizeof profiles / sizeof profiles[0]; i++) {
        const AppProfile *p = &profiles[i];
        if (!memcmp(record, p->record, length) && !memcmp(signature, p->record + 2, 4))
            return p;
    }
    return NULL;
}

static inline int uc_profile_valid_title_char(unsigned char c)
{
    return c >= 0x20u && c <= 0x7Eu;
}

static inline int uc_profile_valid_caps(uint8_t caps)
{
    if (caps & (uint8_t)~UC_PROF_CAP_MASK) return 0;
    unsigned roles = ((caps & UC_PROF_CAP_BROWSER) ? 1u : 0u) +
                     ((caps & UC_PROF_CAP_CALC) ? 1u : 0u) +
                     ((caps & UC_PROF_CAP_VIEWER) ? 1u : 0u) +
                     ((caps & UC_PROF_CAP_GAME) ? 1u : 0u);
    if (roles > 1u) return 0;
    if ((caps & (UC_PROF_CAP_BROWSER | UC_PROF_CAP_CALC)) &&
        (caps & (UC_PROF_CAP_DOCUMENT | UC_PROF_CAP_VOLUME_SHARE))) {
        return 0;
    }
    if ((caps & UC_PROF_CAP_VOLUME_SHARE) && !(caps & UC_PROF_CAP_DOCUMENT)) return 0;
    if ((caps & UC_PROF_CAP_GAME) && (caps & UC_PROF_CAP_VOLUME_SHARE)) return 0;
    return 1;
}

/*
 * Parse either a legacy v1 6-byte 'UPrf' record (requiring matching creator)
 * or a generic v2 'UPrf' record (accepting any creator for 9th+ apps).
 * Returns 1 on success, 0 on malformed/unknown input.
 */
static inline int parseAppProfile(uint32_t creator, const void *record, size_t length, ParsedProfile *out)
{
    if (!record || !out || length == 0) return 0;
    memset(out, 0, sizeof *out);
    const unsigned char *b = (const unsigned char *)record;
    if (b[0] == '1') {
        const AppProfile *p = matchProfile(creator, record, length);
        if (!p) return 0;
        size_t id_len = strlen(p->app_id);
        size_t title_len = strlen(p->name);
        if (id_len == 0 || id_len > UC_PROF_MAX_APP_ID ||
            title_len == 0 || title_len > UC_PROF_MAX_TITLE) {
            return 0;
        }
        out->version = 1;
        out->caps = p->caps;
        out->legacy_slot = p->record[1];
        memcpy(out->app_id, p->app_id, id_len + 1);
        memcpy(out->title, p->name, title_len + 1);
        return 1;
    }
    if (b[0] == '2') {
        if (length < 4) return 0;
        uint8_t caps = b[1];
        if (!uc_profile_valid_caps(caps)) return 0;
        uint8_t id_len = b[2];
        if (id_len == 0 || id_len > UC_PROF_MAX_APP_ID) return 0;
        if (length < (size_t)(4u + id_len)) return 0;
        uint8_t title_len = b[3u + id_len];
        if (title_len == 0 || title_len > UC_PROF_MAX_TITLE) return 0;
        if (length != (size_t)(4u + id_len + title_len)) return 0;
        if (!uc3_valid_app_id(b + 3u, id_len)) return 0;
        for (size_t i = 0; i < title_len; i++) {
            if (!uc_profile_valid_title_char(b[4u + id_len + i])) return 0;
        }
        out->version = 2;
        out->caps = caps;
        out->legacy_slot = 0;
        memcpy(out->app_id, b + 3, id_len);
        out->app_id[id_len] = '\0';
        memcpy(out->title, b + 4 + id_len, title_len);
        out->title[title_len] = '\0';
        return 1;
    }
    return 0;
}
#endif
