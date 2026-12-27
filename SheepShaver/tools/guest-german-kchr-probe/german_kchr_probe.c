/*
 * german_kchr_probe.c - Clean-room Retro68 Classic PowerPC probe for Issue #205
 * Section 3: live Mac OS 9.2.2 v02.28 German QWERTZ KCHR layout vs. key-hold
 * timing (closing #207's remaining live German KCHR gap).
 *
 * Uses only public Mac OS 9 Toolbox, Event Manager, Script Manager, Resource
 * Manager, Memory Manager, and File Manager APIs (zero SheepStation testbench
 * headers or emulator traps). Reads TestOut:PlanData and writes
 * TestOut:german_kchr_journal.txt plus raw saved TEXT byte files
 * TestOut:kchr_burst_<N>.bin for each live WaitNextEvent typing burst.
 *
 * Protocol (dispatched by raw Mac virtual keycode so commands are immune to
 * active KCHR character remapping):
 *   Outside recording:
 *     0x12 ('1') - Activate German QWERTZ KCHR in Mac OS 9.2.2's real
 *                  EventManager path (uses System 'KCHR' ID 3 if present,
 *                  otherwise clean-room German QWERTZ KCHR via smKCHRCache
 *                  with full backup/restore) and verify KeyTranslate.
 *     0x13 ('2') - Restore original US KCHR and verify KeyTranslate.
 *     0x30 (Tab) - Begin recording live WaitNextEvent keyDown bytes.
 *     0x0C ('q') - Restore original US KCHR (if active), flush summary, quit.
 *   During recording:
 *     0x24 (Return) - Finish recording burst, save raw MacRoman bytes to
 *                     TestOut:kchr_burst_<N>.bin, inspect modifier/KeyMap
 *                     release state, and log PASS LIVE_BURST.
 *     Any other key - Record (charCode, virtualKeyCode, modifiers).
 */

#include <Multiverse.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    kFsRtDirID = 2,
    kGermanKchrResID = 3,
    kVkA = 0x00,
    kVkZ = 0x06,
    kVkQ = 0x0C,
    kVkY = 0x10,
    kVk1 = 0x12,
    kVk2 = 0x13,
    kVk7 = 0x1A,
    kVkMinus = 0x1B,
    kVk8 = 0x1C,
    kVkLBracket = 0x21,
    kVkReturn = 0x24,
    kVkQuote = 0x27,
    kVkSemicolon = 0x29,
    kVkTab = 0x30,
    /* EventRecord.modifiers high-byte masks */
    kModControlLeft = 0x1000,
    kModRightOption = 0x4000,
    kModRightControl = 0x8000,
    kModAllModifiers = cmdKey | shiftKey | optionKey | kModControlLeft |
                       rightShiftKey | kModRightOption | kModRightControl
};

/* ---- Clean-room minimal German QWERTZ KCHR binary format ----
 * Inside Macintosh: Text, Appendix C (Keyboard Resources):
 *   uint16_t version (0x0000)
 *   uint8_t  tableSelectionIndex[256] (indexed by (modifiers >> 8) & 0xFF)
 *   uint16_t numTables (3: 0=unshifted, 1=shifted, 2=capsLock)
 *   uint8_t  tables[3][128] (indexed by 7-bit Mac virtual keycode)
 *   uint16_t numDeadKeyRecords (0x0000)
 */
enum {
    kCleanKchrNumTables = 3,
    kCleanKchrSize = 2 + 256 + 2 + (kCleanKchrNumTables * 128) + 2
};

typedef struct Journal {
    short refnum;
    short vrefnum;
    Boolean open;
} Journal;

static void cstr_to_pstr(const char *src, Str255 dst)
{
    size_t n = strlen(src);
    if (n > 255)
        n = 255;
    dst[0] = (unsigned char)n;
    memcpy(dst + 1, src, n);
}

static Boolean find_testout_vref(short *out_vref)
{
    HParamBlockRec pb;
    Str63 vname;
    short idx;
    const char *want = "TestOut";
    size_t wlen = strlen(want);

    for (idx = 1; idx <= 32; ++idx) {
        memset(&pb, 0, sizeof pb);
        memset(vname, 0, sizeof vname);
        pb.volumeParam.ioNamePtr = vname;
        pb.volumeParam.ioVolIndex = idx;
        if (PBHGetVInfoSync(&pb) != noErr)
            break;
        if ((size_t)vname[0] == wlen && memcmp(vname + 1, want, wlen) == 0) {
            *out_vref = pb.volumeParam.ioVRefNum;
            return true;
        }
    }
    return false;
}

static Boolean journal_open(Journal *j, short vref, const char *filename)
{
    FSSpec spec;
    Str255 pname;
    OSErr err;

    memset(j, 0, sizeof *j);
    if (vref == 0)
        return false;
    cstr_to_pstr(filename, pname);
    err = FSMakeFSSpec(vref, kFsRtDirID, pname, &spec);
    if (err != noErr && err != fnfErr)
        return false;
    (void)FSpDelete(&spec);
    if (FSpCreate(&spec, 'ttxt', 'TEXT', smSystemScript) != noErr)
        return false;
    if (FSpOpenDF(&spec, fsRdWrPerm, &j->refnum) != noErr)
        return false;
    j->vrefnum = vref;
    j->open = true;
    return true;
}

static void journal_printf(Journal *j, const char *fmt, ...)
{
    char buf[768];
    va_list ap;
    int len;
    long count;

    if (!j->open)
        return;
    va_start(ap, fmt);
    len = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (len <= 0)
        return;
    if (len >= (int)sizeof buf)
        len = (int)sizeof buf - 1;
    count = (long)len;
    (void)FSWrite(j->refnum, &count, buf);
    (void)FlushVol(NULL, j->vrefnum);
}

static void journal_close(Journal *j)
{
    if (!j->open)
        return;
    (void)FSClose(j->refnum);
    (void)FlushVol(NULL, j->vrefnum);
    j->open = false;
}

static Boolean write_raw_file(short vref, const char *filename,
                              const uint8_t *data, size_t len)
{
    FSSpec spec;
    Str255 pname;
    OSErr err;
    short ref = 0;
    long count = (long)len;

    if (vref == 0)
        return false;
    cstr_to_pstr(filename, pname);
    err = FSMakeFSSpec(vref, kFsRtDirID, pname, &spec);
    if (err != noErr && err != fnfErr)
        return false;
    (void)FSpDelete(&spec);
    if (FSpCreate(&spec, 'ttxt', 'TEXT', smSystemScript) != noErr)
        return false;
    if (FSpOpenDF(&spec, fsRdWrPerm, &ref) != noErr)
        return false;
    err = FSWrite(ref, &count, data);
    (void)FSClose(ref);
    (void)FlushVol(NULL, vref);
    return (err == noErr) && ((size_t)count == len);
}

static Boolean read_plan_nonce(short vref, char *nonce_out, size_t nonce_cap)
{
    FSSpec spec;
    Str255 pname;
    short ref = 0;
    char buf[512];
    long count = (long)(sizeof buf - 1);
    char *line;

    nonce_out[0] = '\0';
    if (vref == 0)
        return false;
    cstr_to_pstr("PlanData", pname);
    if (FSMakeFSSpec(vref, kFsRtDirID, pname, &spec) != noErr)
        return false;
    if (FSpOpenDF(&spec, fsRdPerm, &ref) != noErr)
        return false;
    (void)FSRead(ref, &count, buf);
    (void)FSClose(ref);
    if (count < 0)
        count = 0;
    buf[count] = '\0';

    line = buf;
    while (*line) {
        char *eol = line;
        while (*eol && *eol != '\n' && *eol != '\r')
            ++eol;
        if (*eol) {
            *eol = '\0';
            ++eol;
            while (*eol == '\n' || *eol == '\r')
                ++eol;
        }
        if (strncmp(line, "nonce=", 6) == 0) {
            snprintf(nonce_out, nonce_cap, "%s", line + 6);
            return true;
        }
        line = eol;
    }
    return false;
}

static Boolean keymap_is_down(const uint8_t km[16], int mac_keycode)
{
    if (mac_keycode < 0 || mac_keycode > 127)
        return false;
    return (km[mac_keycode >> 3] & (1u << (mac_keycode & 7))) != 0;
}

static Boolean any_modifier_in_keymap(const uint8_t km[16])
{
    /* ADB/virtual modifier positions in GetKeys():
     *   0x38 LShift, 0x7B RShift, 0x37 Command,
     *   0x3B/0x36 LControl, 0x3E/0x7D RControl, 0x3A LOption, 0x7C ROption.
     */
    return keymap_is_down(km, 0x38) || keymap_is_down(km, 0x7B) ||
           keymap_is_down(km, 0x37) || keymap_is_down(km, 0x3B) ||
           keymap_is_down(km, 0x36) || keymap_is_down(km, 0x3E) ||
           keymap_is_down(km, 0x7D) || keymap_is_down(km, 0x3A) ||
           keymap_is_down(km, 0x7C);
}

static int count_keys_down(const uint8_t km[16])
{
    int i, n = 0;
    for (i = 0; i < 128; ++i) {
        if (keymap_is_down(km, i))
            n++;
    }
    return n;
}

static void draw_window_status(WindowPtr win, const char *line1, const char *line2)
{
    Rect r;
    Str255 p1, p2;

    SetPort((GrafPtr)win);
    r = win->portRect;
    EraseRect(&r);
    TextFont(0);
    TextSize(12);

    cstr_to_pstr(line1, p1);
    MoveTo(18, 40);
    DrawString(p1);

    if (line2 && line2[0]) {
        cstr_to_pstr(line2, p2);
        MoveTo(18, 68);
        DrawString(p2);
    }
}

/* ---- Clean-room German QWERTZ KCHR builder ---- */

static void build_cleanroom_de_kchr(uint8_t out[kCleanKchrSize])
{
    int m, k;
    uint8_t *t0, *t1, *t2;

    memset(out, 0, kCleanKchrSize);

    /* Header: version = 0x0000 (big-endian) */
    out[0] = 0x00;
    out[1] = 0x00;

    /* 256-byte tableSelectionIndex indexed by (modifiers >> 8) & 0xFF:
     *   bit 1 (0x02) = shiftKey, bit 5 (0x20) = rightShiftKey -> table 1
     *   bit 2 (0x04) = alphaLock -> table 2
     *   all others -> table 0
     */
    for (m = 0; m < 256; ++m) {
        if (m & 0x22) {
            out[2 + m] = 1;
        } else if (m & 0x04) {
            out[2 + m] = 2;
        } else {
            out[2 + m] = 0;
        }
    }

    /* numTables = 3 (big-endian) */
    out[258] = 0x00;
    out[259] = (uint8_t)kCleanKchrNumTables;

    t0 = out + 260;
    t1 = t0 + 128;
    t2 = t1 + 128;

    /* Table 0: German QWERTZ unshifted (MacRoman encoding) */
    t0[0x00] = 'a';
    t0[0x01] = 's';
    t0[0x02] = 'd';
    t0[0x03] = 'f';
    t0[0x04] = 'h';
    t0[0x05] = 'g';
    t0[0x06] = 'y'; /* German QWERTZ Y on physical Z slot */
    t0[0x07] = 'x';
    t0[0x08] = 'c';
    t0[0x09] = 'v';
    t0[0x0A] = '<'; /* ISO key */
    t0[0x0B] = 'b';
    t0[0x0C] = 'q';
    t0[0x0D] = 'w';
    t0[0x0E] = 'e';
    t0[0x0F] = 'r';
    t0[0x10] = 'z'; /* German QWERTZ Z on physical Y slot */
    t0[0x11] = 't';
    t0[0x12] = '1';
    t0[0x13] = '2';
    t0[0x14] = '3';
    t0[0x15] = '4';
    t0[0x16] = '6';
    t0[0x17] = '5';
    t0[0x18] = '\'';
    t0[0x19] = '9';
    t0[0x1A] = '7';
    t0[0x1B] = 0xA7; /* MacRoman sharp-s (U+00DF) */
    t0[0x1C] = '8';
    t0[0x1D] = '0';
    t0[0x1E] = '+';
    t0[0x1F] = 'o';
    t0[0x20] = 'u';
    t0[0x21] = 0x9F; /* MacRoman u-umlaut (U+00FC) */
    t0[0x22] = 'i';
    t0[0x23] = 'p';
    t0[0x24] = 0x0D; /* Return */
    t0[0x25] = 'l';
    t0[0x26] = 'j';
    t0[0x27] = 0x8A; /* MacRoman a-umlaut (U+00E4) */
    t0[0x28] = 'k';
    t0[0x29] = 0x9A; /* MacRoman o-umlaut (U+00F6) */
    t0[0x2A] = '#';
    t0[0x2B] = ',';
    t0[0x2C] = '-';
    t0[0x2D] = 'n';
    t0[0x2E] = 'm';
    t0[0x2F] = '.';
    t0[0x30] = 0x09; /* Tab */
    t0[0x31] = ' ';
    t0[0x32] = '^';
    t0[0x33] = 0x08; /* Backspace */
    t0[0x35] = 0x1B; /* Escape */

    /* Table 1: German QWERTZ shifted (MacRoman encoding) */
    memcpy(t1, t0, 128);
    for (k = 0; k < 128; ++k) {
        if (t1[k] >= 'a' && t1[k] <= 'z')
            t1[k] = (uint8_t)(t1[k] - ('a' - 'A'));
    }
    t1[0x0A] = '>';
    t1[0x12] = '!';
    t1[0x13] = '"';
    t1[0x14] = 0xA4; /* MacRoman section sign */
    t1[0x15] = '$';
    t1[0x17] = '%';
    t1[0x16] = '&';
    t1[0x1A] = '/';  /* German Shift+7 -> '/' */
    t1[0x1C] = '(';  /* German Shift+8 -> '(' */
    t1[0x19] = ')';  /* German Shift+9 -> ')' */
    t1[0x1D] = '=';  /* German Shift+0 -> '=' */
    t1[0x1B] = '?';  /* German Shift+sharp-s -> '?' */
    t1[0x1E] = '*';
    t1[0x21] = 0x86; /* MacRoman U-umlaut (U+00DC) */
    t1[0x27] = 0x80; /* MacRoman A-umlaut (U+00C4) */
    t1[0x29] = 0x85; /* MacRoman O-umlaut (U+00D6) */
    t1[0x2A] = '\'';
    t1[0x2B] = ';';
    t1[0x2C] = '_';
    t1[0x2F] = ':';

    /* Table 2: Caps Lock (uppercase letters + umlauts, unshifted digits/symbols) */
    memcpy(t2, t0, 128);
    for (k = 0; k < 128; ++k) {
        if (t2[k] >= 'a' && t2[k] <= 'z')
            t2[k] = (uint8_t)(t2[k] - ('a' - 'A'));
    }
    t2[0x21] = 0x86;
    t2[0x27] = 0x80;
    t2[0x29] = 0x85;

    /* Dead-key record count = 0x0000 */
    out[kCleanKchrSize - 2] = 0x00;
    out[kCleanKchrSize - 1] = 0x00;
}

static uint8_t kchr_translate_one(Ptr kchr_ptr, uint16_t mods, int vk)
{
    uint32_t state = 0;
    uint32_t res;
    uint16_t trans_code = (uint16_t)((mods & 0xFF00u) | ((uint16_t)vk & 0x007Fu));
    if (!kchr_ptr)
        return 0;
    res = KeyTranslate(kchr_ptr, trans_code, &state);
    return (uint8_t)(res & 0xFFu);
}

/* ---- KCHR activation & restore manager ---- */

typedef struct KchrActivation {
    long orig_kchr_id;
    Ptr orig_cache_ptr;
    Size orig_cache_size;
    Ptr sys_de_kchr_ptr;
    uint8_t *saved_cache_bytes;
    Size saved_cache_len;
    Boolean has_sys_de3;
    Boolean de_active;
    char mechanism[48];
} KchrActivation;

static void inspect_kchr_inventory(Journal *j, KchrActivation *act)
{
    short app_res = CurResFile();
    short total_count, sys_count = 0, i;
    char id_list[192];
    size_t pos = 0;
    Handle h3;
    Ptr cache_ptr;

    id_list[0] = '\0';
    act->orig_kchr_id = GetScriptVariable(smRoman, smScriptKeys);
    act->orig_cache_ptr = (Ptr)GetScriptManagerVariable(smKCHRCache);
    act->orig_cache_size = act->orig_cache_ptr ? GetPtrSize(act->orig_cache_ptr) : 0;
    act->has_sys_de3 = false;
    snprintf(act->mechanism, sizeof act->mechanism, "us_default");

    total_count = CountResources('KCHR');
    for (i = 1; i <= total_count; ++i) {
        Handle h = GetIndResource('KCHR', i);
        if (h) {
            INTEGER rid = 0;
            ResType rtype = 0;
            Str255 rname;
            short home = HomeResFile(h);
            memset(rname, 0, sizeof rname);
            GetResInfo(h, &rid, &rtype, rname);
            if (home == 0 || home == 2)
                sys_count++;
            if (rid == kGermanKchrResID)
                act->has_sys_de3 = true;
            if (pos + 16 < sizeof id_list) {
                int w = snprintf(id_list + pos, sizeof id_list - pos,
                                 "%s%d", (pos > 0) ? "," : "", (int)rid);
                if (w > 0)
                    pos += (size_t)w;
            }
        }
    }
    UseResFile(0);
    h3 = Get1Resource('KCHR', kGermanKchrResID);
    if (h3 != NULL)
        act->has_sys_de3 = true;
    UseResFile(app_res);

    cache_ptr = act->orig_cache_ptr;
    journal_printf(
        j,
        "KCHR_INVENTORY orig_id=%ld total=%d sys_count=%d has_sys_de3=%d "
        "ids=%s cache_ptr=0x%08lx cache_size=%ld\n",
        act->orig_kchr_id, (int)total_count, (int)sys_count,
        act->has_sys_de3 ? 1 : 0, id_list[0] ? id_list : "none",
        (unsigned long)(uintptr_t)cache_ptr, (long)act->orig_cache_size);
    journal_printf(
        j,
        "KEYTRANSLATE_US vk10=0x%02x vk06=0x%02x sh1a=0x%02x sh1c=0x%02x "
        "vk27=0x%02x vk29=0x%02x vk21=0x%02x vk1b=0x%02x\n",
        (unsigned)kchr_translate_one(cache_ptr, 0, kVkY),
        (unsigned)kchr_translate_one(cache_ptr, 0, kVkZ),
        (unsigned)kchr_translate_one(cache_ptr, shiftKey, kVk7),
        (unsigned)kchr_translate_one(cache_ptr, shiftKey, kVk8),
        (unsigned)kchr_translate_one(cache_ptr, 0, kVkQuote),
        (unsigned)kchr_translate_one(cache_ptr, 0, kVkSemicolon),
        (unsigned)kchr_translate_one(cache_ptr, 0, kVkLBracket),
        (unsigned)kchr_translate_one(cache_ptr, 0, kVkMinus));
}

static Boolean activate_german_kchr(Journal *j, KchrActivation *act)
{
    uint8_t clean_de[kCleanKchrSize];
    Ptr active_ptr;
    OSErr err;
    uint8_t kt10, kt06, sh1a, sh1c;

    if (act->de_active)
        return true;

    build_cleanroom_de_kchr(clean_de);
    journal_printf(
        j,
        "KEYTRANSLATE_CLEANROOM_DE vk10=0x%02x vk06=0x%02x sh1a=0x%02x sh1c=0x%02x "
        "vk27=0x%02x vk29=0x%02x vk21=0x%02x vk1b=0x%02x\n",
        (unsigned)kchr_translate_one((Ptr)clean_de, 0, kVkY),
        (unsigned)kchr_translate_one((Ptr)clean_de, 0, kVkZ),
        (unsigned)kchr_translate_one((Ptr)clean_de, shiftKey, kVk7),
        (unsigned)kchr_translate_one((Ptr)clean_de, shiftKey, kVk8),
        (unsigned)kchr_translate_one((Ptr)clean_de, 0, kVkQuote),
        (unsigned)kchr_translate_one((Ptr)clean_de, 0, kVkSemicolon),
        (unsigned)kchr_translate_one((Ptr)clean_de, 0, kVkLBracket),
        (unsigned)kchr_translate_one((Ptr)clean_de, 0, kVkMinus));

    /* Path 1: System file already contains 'KCHR' ID 3 (German). */
    if (act->has_sys_de3) {
        err = SetScriptVariable(smRoman, smScriptKeys, kGermanKchrResID);
        KeyScript(smRoman);
        active_ptr = (Ptr)GetScriptManagerVariable(smKCHRCache);
        kt10 = kchr_translate_one(active_ptr, 0, kVkY);
        kt06 = kchr_translate_one(active_ptr, 0, kVkZ);
        journal_printf(
            j,
            "ACTIVATE_ATTEMPT path=system_kchr_3 err=%d cache_ptr=0x%08lx "
            "kt_vk10=0x%02x kt_vk06=0x%02x\n",
            (int)err, (unsigned long)(uintptr_t)active_ptr,
            (unsigned)kt10, (unsigned)kt06);
        if (err == noErr && kt10 == 'z' && kt06 == 'y') {
            act->de_active = true;
            snprintf(act->mechanism, sizeof act->mechanism, "system_kchr_3");
            journal_printf(
                j,
                "PASS ACTIVATE_DE mechanism=system_kchr_3 kchr_id=%ld "
                "kt_vk10=0x%02x kt_vk06=0x%02x\n",
                GetScriptVariable(smRoman, smScriptKeys),
                (unsigned)kt10, (unsigned)kt06);
            return true;
        }
    }

    /* Path 2: Allocate clean-room German QWERTZ KCHR in System heap and install
     * via SetScriptManagerVariable(smKCHRCache, ...).
     */
    if (!act->sys_de_kchr_ptr) {
        act->sys_de_kchr_ptr = NewPtrSysClear(kCleanKchrSize);
        if (act->sys_de_kchr_ptr)
            memcpy(act->sys_de_kchr_ptr, clean_de, kCleanKchrSize);
    }
    if (act->sys_de_kchr_ptr) {
        err = SetScriptManagerVariable(smKCHRCache, (long)(uintptr_t)act->sys_de_kchr_ptr);
        active_ptr = (Ptr)GetScriptManagerVariable(smKCHRCache);
        kt10 = kchr_translate_one(active_ptr, 0, kVkY);
        kt06 = kchr_translate_one(active_ptr, 0, kVkZ);
        sh1a = kchr_translate_one(active_ptr, shiftKey, kVk7);
        sh1c = kchr_translate_one(active_ptr, shiftKey, kVk8);
        journal_printf(
            j,
            "ACTIVATE_ATTEMPT path=set_smKCHRCache err=%d new_ptr=0x%08lx "
            "readback_ptr=0x%08lx kt_vk10=0x%02x kt_vk06=0x%02x sh1a=0x%02x sh1c=0x%02x\n",
            (int)err, (unsigned long)(uintptr_t)act->sys_de_kchr_ptr,
            (unsigned long)(uintptr_t)active_ptr,
            (unsigned)kt10, (unsigned)kt06, (unsigned)sh1a, (unsigned)sh1c);
        if (err == noErr && active_ptr == act->sys_de_kchr_ptr &&
            kt10 == 'z' && kt06 == 'y' && sh1a == '/' && sh1c == '(') {
            act->de_active = true;
            snprintf(act->mechanism, sizeof act->mechanism, "set_smKCHRCache");
            journal_printf(
                j,
                "PASS ACTIVATE_DE mechanism=set_smKCHRCache kchr_id=%ld "
                "kt_vk10=0x%02x kt_vk06=0x%02x sh1a=0x%02x sh1c=0x%02x\n",
                GetScriptVariable(smRoman, smScriptKeys),
                (unsigned)kt10, (unsigned)kt06, (unsigned)sh1a, (unsigned)sh1c);
            return true;
        }
    }

    /* Path 3: If smKCHRCache pointer is read-only via SetScriptManagerVariable,
     * back up the exact system cache buffer contents and overlay our clean-room
     * German QWERTZ KCHR in place (restored byte-for-byte before exit).
     */
    if (act->orig_cache_ptr && act->orig_cache_size >= (Size)kCleanKchrSize) {
        if (!act->saved_cache_bytes) {
            act->saved_cache_bytes = (uint8_t *)malloc((size_t)act->orig_cache_size);
            if (act->saved_cache_bytes) {
                memcpy(act->saved_cache_bytes, act->orig_cache_ptr,
                       (size_t)act->orig_cache_size);
                act->saved_cache_len = act->orig_cache_size;
            }
        }
        if (act->saved_cache_bytes) {
            memcpy(act->orig_cache_ptr, clean_de, kCleanKchrSize);
            active_ptr = (Ptr)GetScriptManagerVariable(smKCHRCache);
            kt10 = kchr_translate_one(active_ptr, 0, kVkY);
            kt06 = kchr_translate_one(active_ptr, 0, kVkZ);
            sh1a = kchr_translate_one(active_ptr, shiftKey, kVk7);
            sh1c = kchr_translate_one(active_ptr, shiftKey, kVk8);
            journal_printf(
                j,
                "ACTIVATE_ATTEMPT path=smKCHRCache_inplace cache_ptr=0x%08lx "
                "cache_size=%ld kt_vk10=0x%02x kt_vk06=0x%02x sh1a=0x%02x sh1c=0x%02x\n",
                (unsigned long)(uintptr_t)active_ptr, (long)act->orig_cache_size,
                (unsigned)kt10, (unsigned)kt06, (unsigned)sh1a, (unsigned)sh1c);
            if (kt10 == 'z' && kt06 == 'y' && sh1a == '/' && sh1c == '(') {
                act->de_active = true;
                snprintf(act->mechanism, sizeof act->mechanism, "smKCHRCache_inplace");
                journal_printf(
                    j,
                    "PASS ACTIVATE_DE mechanism=smKCHRCache_inplace kchr_id=%ld "
                    "kt_vk10=0x%02x kt_vk06=0x%02x sh1a=0x%02x sh1c=0x%02x\n",
                    GetScriptVariable(smRoman, smScriptKeys),
                    (unsigned)kt10, (unsigned)kt06, (unsigned)sh1a, (unsigned)sh1c);
                return true;
            }
        }
    }

    journal_printf(j, "FAIL ACTIVATE_DE reason=no_working_mechanism\n");
    return false;
}

static void restore_us_kchr(Journal *j, KchrActivation *act)
{
    Ptr active_ptr;
    uint8_t kt10, kt06;

    if (!act->de_active)
        return;

    if (strcmp(act->mechanism, "system_kchr_3") == 0) {
        (void)SetScriptVariable(smRoman, smScriptKeys, act->orig_kchr_id);
        KeyScript(smRoman);
    } else if (strcmp(act->mechanism, "set_smKCHRCache") == 0) {
        (void)SetScriptManagerVariable(smKCHRCache, (long)(uintptr_t)act->orig_cache_ptr);
    } else if (strcmp(act->mechanism, "smKCHRCache_inplace") == 0) {
        if (act->orig_cache_ptr && act->saved_cache_bytes && act->saved_cache_len > 0) {
            memcpy(act->orig_cache_ptr, act->saved_cache_bytes, (size_t)act->saved_cache_len);
        }
    }

    act->de_active = false;
    active_ptr = (Ptr)GetScriptManagerVariable(smKCHRCache);
    kt10 = kchr_translate_one(active_ptr, 0, kVkY);
    kt06 = kchr_translate_one(active_ptr, 0, kVkZ);
    if (kt10 == 'y' && kt06 == 'z') {
        journal_printf(
            j,
            "PASS RESTORE_US mechanism=%s kchr_id=%ld kt_vk10=0x%02x kt_vk06=0x%02x\n",
            act->mechanism, GetScriptVariable(smRoman, smScriptKeys),
            (unsigned)kt10, (unsigned)kt06);
    } else {
        journal_printf(
            j,
            "FAIL RESTORE_US mechanism=%s kchr_id=%ld kt_vk10=0x%02x kt_vk06=0x%02x\n",
            act->mechanism, GetScriptVariable(smRoman, smScriptKeys),
            (unsigned)kt10, (unsigned)kt06);
    }
    snprintf(act->mechanism, sizeof act->mechanism, "us_restored");
}

static void cleanup_activation(KchrActivation *act)
{
    if (act->sys_de_kchr_ptr) {
        DisposePtr(act->sys_de_kchr_ptr);
        act->sys_de_kchr_ptr = NULL;
    }
    if (act->saved_cache_bytes) {
        free(act->saved_cache_bytes);
        act->saved_cache_bytes = NULL;
    }
}

/* ---- Main probe event loop ---- */

static void run_probe(Journal *j, short vref, const char *nonce)
{
    Rect bounds;
    Str255 wtitle;
    WindowPtr win;
    EventRecord evt;
    KchrActivation act;
    unsigned long start_ticks = TickCount();
    Boolean running = true;
    Boolean recording = false;
    uint8_t burst_bytes[64];
    int burst_vkeys[64];
    uint16_t burst_mods[64];
    int burst_len = 0;
    int burst_idx = 0;

    memset(&act, 0, sizeof act);

    SetRect(&bounds, 50, 50, 590, 380);
    cstr_to_pstr("GermanKchrProbe", wtitle);
    win = NewWindow(NULL, &bounds, wtitle, true, noGrowDocProc, (WindowPtr)-1, false, 0);
    if (!win) {
        journal_printf(j, "FAIL GERMAN_KCHR reason=no_window\n");
        return;
    }

    inspect_kchr_inventory(j, &act);
    draw_window_status(win, "GermanKchrProbe (US KCHR active)",
                       "Keys: 1=DE-KCHR 2=US-KCHR Tab=start Return=end q=quit");
    journal_printf(j, "READY mode=german-kchr-207 nonce=%s kchr_id=%ld\n",
                   nonce, act.orig_kchr_id);

    while (running) {
        if (TickCount() - start_ticks > 60UL * 240UL) {
            journal_printf(j, "FAIL GERMAN_KCHR reason=safety_timeout\n");
            break;
        }
        if (WaitNextEvent(everyEvent, &evt, 1, NULL)) {
            if (evt.what == updateEvt && (WindowPtr)evt.message == win) {
                BeginUpdate(win);
                draw_window_status(
                    win,
                    act.de_active ? "GermanKchrProbe (German QWERTZ KCHR active)"
                                  : "GermanKchrProbe (US KCHR active)",
                    recording ? "Recording WaitNextEvent keyDown bytes..."
                              : "Ready for host commands");
                EndUpdate(win);
            } else if (evt.what == keyDown || evt.what == autoKey) {
                uint8_t ch = (uint8_t)(evt.message & charCodeMask);
                int vk = (int)((evt.message & keyCodeMask) >> 8);
                uint16_t mods = (uint16_t)evt.modifiers;

                if (recording) {
                    if (vk == kVkReturn) {
                        char hexbuf[200];
                        char vkbuf[200];
                        char fname[64];
                        int i;
                        size_t hpos = 0, vpos = 0;
                        uint8_t km[16];
                        unsigned long wait_up_until;
                        Boolean saved_ok;
                        uint16_t last_mod = (burst_len > 0)
                            ? (uint16_t)(burst_mods[burst_len - 1] & kModAllModifiers)
                            : 0xFFFFu;
                        uint8_t last_byte = (burst_len > 0) ? burst_bytes[burst_len - 1] : 0;
                        int last_vk = (burst_len > 0) ? burst_vkeys[burst_len - 1] : -1;

                        recording = false;
                        hexbuf[0] = '\0';
                        vkbuf[0] = '\0';
                        for (i = 0; i < burst_len; ++i) {
                            if (hpos + 4 < sizeof hexbuf) {
                                int w = snprintf(hexbuf + hpos, sizeof hexbuf - hpos,
                                                 "%02x", (unsigned)burst_bytes[i]);
                                if (w > 0)
                                    hpos += (size_t)w;
                            }
                            if (vpos + 5 < sizeof vkbuf) {
                                int w = snprintf(vkbuf + vpos, sizeof vkbuf - vpos,
                                                 "%s%02x", (i > 0) ? "," : "",
                                                 (unsigned)(burst_vkeys[i] & 0x7F));
                                if (w > 0)
                                    vpos += (size_t)w;
                            }
                        }

                        snprintf(fname, sizeof fname, "kchr_burst_%d.bin", burst_idx);
                        saved_ok = write_raw_file(vref, fname, burst_bytes, (size_t)burst_len);

                        /* Wait briefly for Return key-up and verify zero stuck modifiers. */
                        wait_up_until = TickCount() + 18;
                        memset(km, 0, sizeof km);
                        while (TickCount() < wait_up_until) {
                            EventRecord uevt;
                            (void)WaitNextEvent(keyUpMask, &uevt, 1, NULL);
                            GetKeys(km);
                            if (count_keys_down(km) == 0)
                                break;
                        }
                        GetKeys(km);

                        journal_printf(
                            j,
                            "PASS LIVE_BURST idx=%d layout=%s mechanism=%s kchr_id=%ld "
                            "len=%d hex=%s vkeys=%s last_vk=0x%02x last_byte=0x%02x "
                            "last_mod=0x%04x stuck_mods=%d keys_down=%d saved=%d file=%s\n",
                            burst_idx, act.de_active ? "de" : "us", act.mechanism,
                            GetScriptVariable(smRoman, smScriptKeys),
                            burst_len, hexbuf[0] ? hexbuf : "empty",
                            vkbuf[0] ? vkbuf : "empty",
                            (unsigned)(last_vk & 0xFF), (unsigned)last_byte,
                            (unsigned)last_mod,
                            any_modifier_in_keymap(km) ? 1 : 0,
                            count_keys_down(km), saved_ok ? 1 : 0, fname);
                        burst_idx++;
                    } else if (burst_len < (int)(sizeof burst_bytes)) {
                        burst_bytes[burst_len] = ch;
                        burst_vkeys[burst_len] = vk;
                        burst_mods[burst_len] = mods;
                        burst_len++;
                    }
                } else if (vk == kVk1) {
                    (void)activate_german_kchr(j, &act);
                    draw_window_status(
                        win,
                        act.de_active ? "GermanKchrProbe (German QWERTZ KCHR active)"
                                      : "GermanKchrProbe (German activation FAILED)",
                        act.mechanism);
                } else if (vk == kVk2) {
                    restore_us_kchr(j, &act);
                    draw_window_status(win, "GermanKchrProbe (US KCHR restored)",
                                       act.mechanism);
                } else if (vk == kVkTab) {
                    recording = true;
                    burst_len = 0;
                } else if (vk == kVkQ) {
                    running = false;
                }
            }
        }
    }

    restore_us_kchr(j, &act);
    cleanup_activation(&act);
    DisposeWindow(win);
    journal_printf(j, "SUMMARY mode=german-kchr-207 bursts=%d done=1\n", burst_idx);
}

int main(void)
{
    short vref = 0;
    Journal j;
    char nonce[64];

    InitGraf(&qd.thePort);
    InitFonts();
    InitWindows();
    InitMenus();
    TEInit();
    InitDialogs(NULL);
    InitCursor();
    FlushEvents(everyEvent, 0);

    (void)find_testout_vref(&vref);
    if (!read_plan_nonce(vref, nonce, sizeof nonce))
        snprintf(nonce, sizeof nonce, "default");
    (void)journal_open(&j, vref, "german_kchr_journal.txt");

    run_probe(&j, vref, nonce);

    journal_close(&j);
    return 0;
}
