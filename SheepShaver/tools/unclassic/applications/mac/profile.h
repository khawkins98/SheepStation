#ifndef UNCLASSIC_APP_PROFILE_H
#define UNCLASSIC_APP_PROFILE_H

#include "../../../../src/include/unclassic_abi_v3.h"
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/*
 * 'UPrf' #128 resource format (v2 generic self-describing record, up to 99 bytes):
 *   byte 0:                  '2' (0x32)
 *   byte 1:                  caps bitmask (UC_PROF_CAP_*)
 *   byte 2:                  app_id_len (1..64)
 *   bytes 3..3+app_id_len-1: ASCII app_id (^[a-z0-9][a-z0-9._-]{0,63}$)
 *   byte 3+app_id_len:       title_len (1..31)
 *   next title_len bytes:    ASCII window/menu title (printable 0x20..0x7E)
 *   total length = 4 + app_id_len + title_len
 */
enum {
    UC_PROF_CAP_BROWSER  = 1u << 0,
    UC_PROF_CAP_DOCUMENT = 1u << 1,
    UC_PROF_CAP_MASK     = UC_PROF_CAP_BROWSER | UC_PROF_CAP_DOCUMENT
};

enum {
    UC_PROF_MAX_APP_ID = 64u,
    UC_PROF_MAX_TITLE  = 31u
};

typedef struct {
    uint8_t version;
    uint8_t caps;
    char app_id[UC_PROF_MAX_APP_ID + 1];
    char title[UC_PROF_MAX_TITLE + 1];
} ParsedProfile;

static inline int uc_profile_valid_title_char(unsigned char c)
{
    return c >= 0x20u && c <= 0x7Eu;
}

static inline int uc_profile_valid_caps(uint8_t caps)
{
    if (caps & (uint8_t)~UC_PROF_CAP_MASK) return 0;
    if ((caps & UC_PROF_CAP_BROWSER) && (caps & UC_PROF_CAP_DOCUMENT)) return 0;
    return 1;
}

/*
 * Parse a generic v2 'UPrf' record (accepting any creator).
 * Returns 1 on success, 0 on malformed/unknown input.
 */
static inline int parseAppProfile(uint32_t creator, const void *record, size_t length, ParsedProfile *out)
{
    (void)creator;
    if (!record || !out || length < 4) return 0;
    memset(out, 0, sizeof *out);
    const unsigned char *b = (const unsigned char *)record;
    if (b[0] != '2') return 0;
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
    memcpy(out->app_id, b + 3, id_len);
    out->app_id[id_len] = '\0';
    memcpy(out->title, b + 4 + id_len, title_len);
    out->title[title_len] = '\0';
    return 1;
}
#endif
