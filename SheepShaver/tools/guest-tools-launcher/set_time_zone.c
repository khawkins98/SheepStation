/*
 * "Set Time Zone": SheepStation Guest Tools helper (#3769).
 *
 * Reads the host-generated "Host Time Zone" document beside this application, shows the
 * guest's current MachineLocation GMT offset and DST state alongside the host's, and on
 * explicit user confirmation updates only MachineLocation.u.gmtDelta (preserving latitude
 * and longitude) via WriteLocation. Installs no INITs or background software.
 */
#include "guest_tools_common.h"

/*
 * Retro68's Multiverse.h omits OSUtils.h's MachineLocation, ReadLocation, and WriteLocation,
 * though InterfaceLib exports both symbols. Declare the exact mac68k-aligned Universal
 * Interfaces 3.4 layout and assert size/offsets at compile time.
 */
#pragma pack(push, 2)
typedef struct MachineLocation {
    Fract latitude;
    Fract longitude;
    union {
        SInt8 dlsDelta;
        SInt32 gmtDelta;
    } u;
} MachineLocation;
#pragma pack(pop)

_Static_assert(sizeof(MachineLocation) == 12, "OSUtils.h MachineLocation layout");
_Static_assert(__builtin_offsetof(MachineLocation, longitude) == 4, "OSUtils.h MachineLocation");
_Static_assert(__builtin_offsetof(MachineLocation, u) == 8, "OSUtils.h MachineLocation");

extern pascal void ReadLocation(MachineLocation *loc);
extern pascal void WriteLocation(const MachineLocation *loc);

enum {
    kMaxGmtOffsetSeconds = 86400
};

typedef struct {
    SInt32 gmt_offset_seconds;
    Boolean dst;
    char tz_name[64];
} HostTimezone;

typedef struct {
    char *buf;
    size_t cap;
    size_t len;
} StrBuilder;

static void sb_init(StrBuilder *sb, char *buf, size_t cap)
{
    sb->buf = buf;
    sb->cap = cap;
    sb->len = 0;
    if (cap > 0) buf[0] = '\0';
}

static void sb_append_char(StrBuilder *sb, char ch)
{
    if (sb->len + 1 < sb->cap) {
        sb->buf[sb->len++] = ch;
        sb->buf[sb->len] = '\0';
    }
}

static void sb_append_cstr(StrBuilder *sb, const char *s)
{
    if (s == NULL) return;
    while (*s != '\0') {
        sb_append_char(sb, *s++);
    }
}

static void sb_append_two_digits(StrBuilder *sb, unsigned int val)
{
    sb_append_char(sb, (char)('0' + (val / 10U) % 10U));
    sb_append_char(sb, (char)('0' + (val % 10U)));
}

static void sb_append_uint(StrBuilder *sb, unsigned long val)
{
    char tmp[16];
    size_t n = 0;
    if (val == 0) {
        sb_append_char(sb, '0');
        return;
    }
    while (val > 0 && n < sizeof tmp) {
        tmp[n++] = (char)('0' + (val % 10UL));
        val /= 10UL;
    }
    while (n > 0) {
        sb_append_char(sb, tmp[--n]);
    }
}

static void sb_append_gmt_offset(StrBuilder *sb, SInt32 offset_seconds)
{
    unsigned long abs_sec;
    unsigned long hours;
    unsigned int mins;
    unsigned int secs;

    sb_append_cstr(sb, "GMT");
    if (offset_seconds < 0) {
        sb_append_char(sb, '-');
        abs_sec = (unsigned long)(-(long)offset_seconds);
    } else {
        sb_append_char(sb, '+');
        abs_sec = (unsigned long)offset_seconds;
    }
    hours = abs_sec / 3600UL;
    mins = (unsigned int)((abs_sec % 3600UL) / 60UL);
    secs = (unsigned int)(abs_sec % 60UL);
    if (hours < 100UL) {
        sb_append_two_digits(sb, (unsigned int)hours);
    } else {
        sb_append_uint(sb, hours);
    }
    sb_append_char(sb, ':');
    sb_append_two_digits(sb, mins);
    if (secs != 0) {
        sb_append_char(sb, ':');
        sb_append_two_digits(sb, secs);
    }
}

static Boolean parse_signed_int32(const char *s, SInt32 *out)
{
    Boolean neg = false;
    long val = 0;
    if (s == NULL || *s == '\0') return false;
    if (*s == '-') {
        neg = true;
        s++;
    } else if (*s == '+') {
        s++;
    }
    if (*s == '\0') return false;
    while (*s != '\0') {
        if (*s < '0' || *s > '9') return false;
        val = val * 10L + (long)(*s - '0');
        if (val > kMaxGmtOffsetSeconds) return false;
        s++;
    }
    *out = (SInt32)(neg ? -val : val);
    return true;
}

static Boolean parse_host_timezone(char *buf, size_t len, HostTimezone *out)
{
    size_t pos = 0;
    Boolean saw_header = false;
    Boolean saw_offset = false;
    Boolean saw_dst = false;
    Boolean saw_tz = false;

    memset(out, 0, sizeof *out);
    while (pos < len) {
        size_t start;
        size_t end;
        char *line;

        while (pos < len && (buf[pos] == '\r' || buf[pos] == '\n')) pos++;
        if (pos >= len || buf[pos] == '\0') break;
        start = pos;
        while (pos < len && buf[pos] != '\r' && buf[pos] != '\n' && buf[pos] != '\0') pos++;
        end = pos;
        if (pos < len && buf[pos] == '\0') {
            /* Valid SHEEPSTATION-TIMEZONE/1 text never contains embedded NUL bytes. */
            return false;
        }
        buf[end] = '\0';
        line = buf + start;
        if (pos < len) pos++;

        if (!saw_header) {
            if (strcmp(line, "SHEEPSTATION-TIMEZONE/1") != 0) return false;
            saw_header = true;
            continue;
        }

        if (strncmp(line, "GMT_OFFSET_SECONDS=", 19) == 0) {
            if (saw_offset || !parse_signed_int32(line + 19, &out->gmt_offset_seconds))
                return false;
            saw_offset = true;
        } else if (strncmp(line, "DST=", 4) == 0) {
            const char *v = line + 4;
            if (saw_dst) return false;
            if (strcmp(v, "0") == 0) out->dst = false;
            else if (strcmp(v, "1") == 0) out->dst = true;
            else return false;
            saw_dst = true;
        } else if (strncmp(line, "TZ_NAME=", 8) == 0) {
            const char *v = line + 8;
            size_t vlen = strlen(v);
            size_t i;
            if (saw_tz || vlen == 0) return false;
            for (i = 0; i < vlen; i++) {
                unsigned char ch = (unsigned char)v[i];
                if (ch < 0x20 || ch > 0x7E) return false;
            }
            if (vlen >= sizeof out->tz_name) vlen = sizeof out->tz_name - 1;
            memcpy(out->tz_name, v, vlen);
            out->tz_name[vlen] = '\0';
            saw_tz = true;
        } else {
            return false;
        }
    }
    return saw_header && saw_offset && saw_dst && saw_tz;
}

int main(void)
{
    FSSpec spec;
    char file_buf[1024];
    size_t file_len = 0;
    HostTimezone host_tz;
    MachineLocation loc;
    UInt32 raw_loc;
    UInt8 guest_dls;
    SInt32 guest_offset;
    Boolean guest_dst;
    char expl_cstr[256];
    Str255 expl_pstr;
    StrBuilder sb;
    OSErr err;

    gt_init_toolbox();

    err = gt_document_beside_me("\pHost Time Zone", &spec);
    if (err != noErr) {
        gt_alert(kAlertStopAlert,
                 "\p\"Host Time Zone\" was not found beside this program.",
                 "\pRun Set Time Zone from the SheepStation Guest Tools disc.");
        return 0;
    }

    err = gt_read_file_text(&spec, file_buf, sizeof file_buf, &file_len);
    if (err != noErr) {
        gt_alert(kAlertStopAlert,
                 "\pCould not read \"Host Time Zone\".",
                 "\pMake sure the Guest Tools disc is readable and try again.");
        return 0;
    }

    if (file_len == 0 || file_buf[0] == '\0' || !parse_host_timezone(file_buf, file_len, &host_tz)) {
        gt_alert(kAlertStopAlert,
                 "\p\"Host Time Zone\" is missing valid time zone data.",
                 "\pEject Guest Tools and choose Insert Guest Tools again in SheepStation.");
        return 0;
    }

    memset(&loc, 0, sizeof loc);
    ReadLocation(&loc);
    raw_loc = (UInt32)loc.u.gmtDelta;
    guest_dls = (UInt8)((raw_loc >> 24) & 0xFFU);
    guest_offset = (SInt32)(raw_loc & 0x00FFFFFFUL);
    if (guest_offset & 0x00800000L) {
        guest_offset |= (SInt32)0xFF000000UL;
    }
    guest_dst = (guest_dls != 0);

    sb_init(&sb, expl_cstr, sizeof expl_cstr);
    sb_append_cstr(&sb, "Current Mac: ");
    sb_append_gmt_offset(&sb, guest_offset);
    sb_append_cstr(&sb, guest_dst ? ", DST on" : ", DST off");
    sb_append_char(&sb, '\r');
    sb_append_cstr(&sb, "Host: ");
    sb_append_gmt_offset(&sb, host_tz.gmt_offset_seconds);
    sb_append_cstr(&sb, host_tz.dst ? ", DST on (" : ", DST off (");
    sb_append_cstr(&sb, host_tz.tz_name);
    sb_append_char(&sb, ')');
    gt_cstr_to_pstr(expl_cstr, expl_pstr);

    if (!gt_confirm("\pSet Mac time zone to match the host?", expl_pstr, "\pSet Time Zone", "\pCancel")) {
        return 0;
    }

    /* Preserve loc.latitude and loc.longitude; update only gmtDelta low 24 bits + dlsDelta byte. */
    loc.u.gmtDelta = (SInt32)((host_tz.dst ? 0x80000000UL : 0x00000000UL) |
                              (((UInt32)host_tz.gmt_offset_seconds) & 0x00FFFFFFUL));
    WriteLocation(&loc);
    gt_emit_guest_tools_installed(0UL, false, true);

    sb_init(&sb, expl_cstr, sizeof expl_cstr);
    sb_append_cstr(&sb, "This Mac is now set to ");
    sb_append_gmt_offset(&sb, host_tz.gmt_offset_seconds);
    sb_append_cstr(&sb, host_tz.dst ? ", DST on (" : ", DST off (");
    sb_append_cstr(&sb, host_tz.tz_name);
    sb_append_cstr(&sb, ").");
    gt_cstr_to_pstr(expl_cstr, expl_pstr);
    gt_alert(kAlertNoteAlert, "\pTime zone updated.", expl_pstr);

    return 0;
}
