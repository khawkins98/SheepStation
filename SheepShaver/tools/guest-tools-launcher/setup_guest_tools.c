/*
 * "Setup Guest Tools": manifest-driven setup wizard for SheepStation Guest Tools (#3769).
 *
 * Reads ":Guest Tools Index" (SHEEPSTATION-WIZARD/1) beside this application rather than
 * hardcoding any component list. Checks ":Secure Web Certificate:SheepStation CA.crt" when
 * an item declares applies_when "sheepssl-on" (default-unchecking and noting "Certificate not ready"
 * if empty/missing, never hiding any item). Shows native selection and review pages,
 * then runs each selected item in order ("run" waits cooperatively; "interactive"
 * yields and prompts Next / Skip / Stop Wizard) and concludes with per-tool results.
 *
 * WC-3a atomic update mechanics & diagnostics (Tier 2 clean-room, zero code copied):
 * Behavioral/contract inspiration: Ptolemy v1.0-gold (dadanobel/ptolemy,
 * commit 0f2112f4686204bd01d5a381d0adaee706b013ab, GPL-2.0-or-later),
 * product/InstallCore.swift (classicVersion, installClassicATI, toolsDigest,
 * L814-836, 1367-1387). Implemented independently against SheepStation's
 * Mac OS 9 Toolbox Setup Guest Tools wizard:
 *   - Publishes the versioned installed receipt LAST after FlushVol for atomic
 *     retry safety on partial failure.
 *   - Checks localized Extensions (Disabled) via Folder Manager ('extD') plus
 *     localized suffix matching before overwriting disabled extensions, and
 *     surfaces read-only ATI disabled-extension advisories.
 *   - Records deterministic tools_digest from Guest Tools Index for upgrade detection.
 *   - Advises when System Folder:Preferences:Display Preferences may be stale.
 */
#include "guest_tools_common.h"
#ifdef SETUP_GUEST_TOOLS_HOST_TEST
#define GT_SETTINGS_QUERY_HOST_TEST 1
#endif
#include "gt_settings_query.h"
#include <stdio.h>
#include <stdlib.h>

#ifndef SETUP_GUEST_TOOLS_HOST_TEST
typedef SInt32 OSStatus;
typedef UInt16 ThemeBrush;
typedef UInt16 ThemeFontID;
typedef SInt16 ControlPartCode;

enum {
    kThemeBrushDialogBackgroundActive = 1,
    kThemeBrushDialogBackgroundInactive = 2,
    kThemeSystemFont = 0,
    kThemeSmallSystemFont = 1,
    kControlEntireControl = 0,
    kControlPushButtonDefaultTag = 'dflt',
    kSmSystemScript = -1,
    kTeJustLeft = 0
};

extern pascal OSStatus RegisterAppearanceClient(void);
extern pascal OSStatus CreateRootControl(WindowPtr inWindow, ControlHandle *outControl);
extern pascal OSStatus SetThemeWindowBackground(WindowPtr inWindow, ThemeBrush inBrush,
                                                Boolean inUpdate);
extern pascal OSErr SetControlData(ControlHandle inControl, ControlPartCode inPart,
                                   ResType inTagName, Size inSize, const void *inData);
extern pascal OSErr ActivateControl(ControlHandle inControl);
extern pascal OSErr DeactivateControl(ControlHandle inControl);
extern pascal OSStatus UseThemeFont(ThemeFontID inFontID, ScriptCode inScript);
#else
typedef void *ControlHandle;
#endif

enum {
    kMaxWizardItemsCap = 256,
    kMaxWizardIndexBytes = 64 * 1024,
    kMaxVisibleChooseRows = 12,
    kMaxVisibleReviewRows = 13,
    kModeRun = 0,
    kModeInteractive = 1
};

typedef enum {
    kOutcomeNotSelected = 0,
    kOutcomePending,
    kOutcomeRan,
    kInstalled, kRemoved, kCanceled, kChildError,
    kOutcomeSkipped,
    kOutcomeFailed
} ItemOutcome;

typedef enum {
    kWaitFinished = 0,
    kWaitSkipped,
    kWaitStopWizard
} WaitResult;

typedef struct {
    long order;
    Boolean default_checked;
    Boolean initial_checked;
    Boolean checked;
    Boolean ca_not_ready;
    int mode;
    char id[64];
    char name[64];
    char folder[32];
    char entry[32];
    char applies_when[32];
    char summary[144];
    ItemOutcome outcome;
} WizardItem;

typedef struct {
    long disc_version;
    char tools_digest[80];
    int count;
    int capacity;
    WizardItem *items;
} WizardManifest;

static void free_wizard_manifest(WizardManifest *m)
{
    if (m == NULL) return;
    free(m->items);
    memset(m, 0, sizeof *m);
}

typedef struct {
    Boolean present;
    long disc_version;
    char tools_digest[80];
    char display_sig[64];
} ToolsReceipt;

enum {
    kUpgradeNone = 0,
    kUpgradeUpToDate = 1,
    kUpgradeAvailable = 2
};

static void copy_cstr(char *dst, size_t cap, const char *src)
{
    size_t len;
    if (cap == 0) return;
    if (src == NULL) {
        dst[0] = '\0';
        return;
    }
    len = strlen(src);
    if (len >= cap) len = cap - 1;
    memcpy(dst, src, len);
    dst[len] = '\0';
}

static Boolean parse_positive_int(const char *s, long min_val, long *out)
{
    long val = 0;
    if (s == NULL || *s == '\0') return false;
    while (*s != '\0') {
        if (*s < '0' || *s > '9') return false;
        if (val > 10000000L) return false;
        val = val * 10L + (long)(*s - '0');
        s++;
    }
    if (val < min_val) return false;
    *out = val;
    return true;
}

static Boolean parse_item_line(char *line, WizardItem *item)
{
    char *fields[10];
    int nf = 0;
    char *p = line;
    long order = 0;
    Boolean def_checked = false;
    int mode = kModeRun;

    fields[nf++] = p;
    while (*p != '\0') {
        if (*p == '|') {
            if (nf >= 10) return false;
            *p = '\0';
            fields[nf++] = p + 1;
        }
        p++;
    }
    if (nf != 10) return false;
    if (strcmp(fields[0], "ITEM") != 0) return false;
    if (!parse_positive_int(fields[1], 1, &order)) return false;

    if (strcmp(fields[2], "0") == 0) def_checked = false;
    else if (strcmp(fields[2], "1") == 0) def_checked = true;
    else return false;

    if (strcmp(fields[3], "run") == 0) mode = kModeRun;
    else if (strcmp(fields[3], "interactive") == 0) mode = kModeInteractive;
    else return false;

    if (fields[4][0] == '\0' || strlen(fields[4]) >= sizeof item->id) return false;
    if (fields[5][0] == '\0' || strlen(fields[5]) >= sizeof item->name) return false;
    if (fields[6][0] == '\0' || strlen(fields[6]) > 31 || strchr(fields[6], ':') != NULL) return false;
    if (fields[7][0] == '\0' || strlen(fields[7]) > 31 || strchr(fields[7], ':') != NULL) return false;
    if (fields[8][0] == '\0' || strlen(fields[8]) >= sizeof item->applies_when) return false;

    memset(item, 0, sizeof *item);
    item->order = order;
    item->default_checked = def_checked;
    item->mode = mode;
    copy_cstr(item->id, sizeof item->id, fields[4]);
    copy_cstr(item->name, sizeof item->name, fields[5]);
    copy_cstr(item->folder, sizeof item->folder, fields[6]);
    copy_cstr(item->entry, sizeof item->entry, fields[7]);
    copy_cstr(item->applies_when, sizeof item->applies_when, fields[8]);
    copy_cstr(item->summary, sizeof item->summary, fields[9]);
    return true;
}

static Boolean is_valid_digest_token(const char *s)
{
    size_t n;
    if (s == NULL || *s == '\0') return false;
    n = strlen(s);
    if (n >= 80) return false;
    if (strcmp(s, "-") == 0) return true;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        Boolean ok = (c >= '0' && c <= '9') ||
                     (c >= 'a' && c <= 'f') ||
                     (c >= 'A' && c <= 'F');
        if (!ok) return false;
    }
    return true;
}

static Boolean parse_wizard_index(char *buf, size_t len, WizardManifest *out)
{
    size_t pos = 0;
    Boolean saw_header = false;
    Boolean saw_version = false;
    Boolean saw_digest = false;

    memset(out, 0, sizeof *out);
    if (len == 0 || memchr(buf, '\0', len) != NULL) return false;

    while (pos < len) {
        size_t start;
        size_t end;
        char *line;

        while (pos < len && (buf[pos] == '\r' || buf[pos] == '\n')) pos++;
        if (pos >= len) break;
        start = pos;
        while (pos < len && buf[pos] != '\r' && buf[pos] != '\n') pos++;
        end = pos;
        buf[end] = '\0';
        line = buf + start;
        if (pos < len) pos++;

        if (!saw_header) {
            if (strcmp(line, "SHEEPSTATION-WIZARD/1") != 0) goto fail;
            saw_header = true;
            continue;
        }
        if (!saw_version) {
            if (strncmp(line, "DISC_VERSION=", 13) != 0 ||
                !parse_positive_int(line + 13, 1, &out->disc_version)) {
                goto fail;
            }
            saw_version = true;
            continue;
        }
        if (!saw_digest && out->count == 0 && strncmp(line, "TOOLS_DIGEST=", 13) == 0) {
            const char *dig = line + 13;
            if (!is_valid_digest_token(dig) || strcmp(dig, "-") == 0) {
                goto fail;
            }
            copy_cstr(out->tools_digest, sizeof out->tools_digest, dig);
            saw_digest = true;
            continue;
        }
        if (out->count >= kMaxWizardItemsCap) {
            /* Never offer to run a silently truncated setup plan. */
            goto fail;
        }
        if (out->count >= out->capacity) {
            int next_cap = out->capacity == 0 ? 16 : out->capacity * 2;
            WizardItem *grown;
            if (next_cap > kMaxWizardItemsCap) next_cap = kMaxWizardItemsCap;
            grown = (WizardItem *)realloc(out->items, (size_t)next_cap * sizeof(WizardItem));
            if (grown == NULL) goto fail;
            out->items = grown;
            out->capacity = next_cap;
        }
        if (!parse_item_line(line, &out->items[out->count])) {
            goto fail;
        }
        out->count++;
    }

    if (saw_header && saw_version && out->count > 0) {
        return true;
    }

fail:
    free_wizard_manifest(out);
    return false;
}

static size_t format_tools_receipt(char *buf, size_t cap, long disc_version,
                                   const char *tools_digest, const char *display_sig)
{
    const char *dig = (tools_digest && tools_digest[0] != '\0') ? tools_digest : "-";
    const char *sig = (display_sig && display_sig[0] != '\0') ? display_sig : "-";
    int n;

    if (buf == NULL || cap == 0 || disc_version < 1) return 0;
    n = snprintf(buf, cap,
                 "SHEEPSTATION-TOOLS-RECEIPT/1\rDISC_VERSION=%ld\rTOOLS_DIGEST=%s\rDISPLAY_SIG=%s\r",
                 disc_version, dig, sig);
    if (n < 0 || (size_t)n >= cap) {
        buf[0] = '\0';
        return 0;
    }
    return (size_t)n;
}

static Boolean parse_tools_receipt(char *buf, size_t len, ToolsReceipt *out)
{
    size_t pos = 0;
    Boolean saw_header = false;
    Boolean saw_version = false;

    memset(out, 0, sizeof *out);
    if (len == 0 || memchr(buf, '\0', len) != NULL) return false;

    while (pos < len) {
        size_t start;
        size_t end;
        char *line;

        while (pos < len && (buf[pos] == '\r' || buf[pos] == '\n')) pos++;
        if (pos >= len) break;
        start = pos;
        while (pos < len && buf[pos] != '\r' && buf[pos] != '\n') pos++;
        end = pos;
        buf[end] = '\0';
        line = buf + start;
        if (pos < len) pos++;

        if (!saw_header) {
            if (strcmp(line, "SHEEPSTATION-TOOLS-RECEIPT/1") != 0) return false;
            saw_header = true;
            continue;
        }
        if (strncmp(line, "DISC_VERSION=", 13) == 0) {
            if (!parse_positive_int(line + 13, 1, &out->disc_version)) return false;
            saw_version = true;
        } else if (strncmp(line, "TOOLS_DIGEST=", 13) == 0) {
            if (!is_valid_digest_token(line + 13)) return false;
            if (strcmp(line + 13, "-") != 0) {
                copy_cstr(out->tools_digest, sizeof out->tools_digest, line + 13);
            }
        } else if (strncmp(line, "DISPLAY_SIG=", 12) == 0) {
            if (strlen(line + 12) >= sizeof out->display_sig) return false;
            if (strcmp(line + 12, "-") != 0) {
                copy_cstr(out->display_sig, sizeof out->display_sig, line + 12);
            }
        }
    }

    out->present = saw_header && saw_version;
    return out->present;
}

static int tools_upgrade_status(const WizardManifest *m, const ToolsReceipt *rcpt)
{
    if (!rcpt || !rcpt->present) return kUpgradeNone;
    if (rcpt->disc_version != m->disc_version) return kUpgradeAvailable;
    if (m->tools_digest[0] != '\0') {
        if (rcpt->tools_digest[0] == '\0' || strcmp(rcpt->tools_digest, m->tools_digest) != 0) {
            return kUpgradeAvailable;
        }
    }
    return kUpgradeUpToDate;
}

static Boolean ascii_contains_ci(const char *haystack, const char *needle)
{
    size_t hlen, nlen, i, j;
    if (haystack == NULL || needle == NULL) return false;
    hlen = strlen(haystack);
    nlen = strlen(needle);
    if (nlen == 0 || nlen > hlen) return false;
    for (i = 0; i <= hlen - nlen; i++) {
        Boolean match = true;
        for (j = 0; j < nlen; j++) {
            unsigned char a = (unsigned char)haystack[i + j];
            unsigned char b = (unsigned char)needle[j];
            if (a >= 'A' && a <= 'Z') a = (unsigned char)(a - 'A' + 'a');
            if (b >= 'A' && b <= 'Z') b = (unsigned char)(b - 'A' + 'a');
            if (a != b) {
                match = false;
                break;
            }
        }
        if (match) return true;
    }
    return false;
}

/* Match localized Mac OS 9 disabled-extensions folder names when Folder Manager ('extD')
 * fallback scanning is needed (never assumes English-only). */
static Boolean is_localized_disabled_folder_name(const char *name)
{
    static const char *const kDisabledTags[] = {
        "(Disabled)",
        "(disabled)",
        "(Deaktiv",
        "(Disattiv",
        "(Desactiv",
        "(Uit",
        "(\x8e\x67\x97\x70\x92\xe2\x8e\x7e", /* MacJapanese partial disabled suffix */
        "\x81\x69\x8e\x67\x97\x70\x92\xe2\x8e\x7e\x81\x6a" /* MacJapanese fullwidth disabled suffix */
    };
    static const char *const kExtPrefixes[] = {
        "Extensions",
        "Extensi",
        "Systemerweiterungen",
        "Estensioni",
        "Extensies",
        "Till\x8agg", /* Swedish MacRoman "Tillagg" */
        "\x8b\x40\x94\x5c\x8a\x67\x92\xa3" /* MacJapanese Extensions folder name */
    };
    size_t i;
    Boolean has_ext = false;
    if (name == NULL || name[0] == '\0') return false;
    for (i = 0; i < sizeof(kExtPrefixes) / sizeof(kExtPrefixes[0]); i++) {
        if (ascii_contains_ci(name, kExtPrefixes[i])) {
            has_ext = true;
            break;
        }
    }
    if (!has_ext) return false;
    if (ascii_contains_ci(name, "d\x8esactiv") || ascii_contains_ci(name, "desactiv")) {
        return true;
    }
    for (i = 0; i < sizeof(kDisabledTags) / sizeof(kDisabledTags[0]); i++) {
        if (strstr(name, kDisabledTags[i]) != NULL || ascii_contains_ci(name, kDisabledTags[i])) {
            return true;
        }
    }
    return false;
}

static Boolean is_enhanced_only_item(const WizardItem *item)
{
    if (item == NULL) return false;
    return strcmp(item->applies_when, "enhanced") == 0 ||
           strcmp(item->applies_when, "os93") == 0 ||
           ascii_contains_ci(item->id, "os93") ||
           ascii_contains_ci(item->id, "sheepstation-os");
}

static void filter_manifest_for_capability(WizardManifest *m, Boolean enhanced)
{
    int keep = 0;
    if (m == NULL || m->items == NULL || enhanced) return;
    for (int i = 0; i < m->count; i++) {
        if (!is_enhanced_only_item(&m->items[i])) {
            if (keep != i) m->items[keep] = m->items[i];
            keep++;
        }
    }
    m->count = keep;
}

typedef struct {
    OSErr (*publish_fn)(long disc_version, const char *tools_digest, const char *display_sig);
    Boolean (*emit_fn)(unsigned long disc_version, Boolean cert_installed, Boolean tz_installed);
    void (*alert_fn)(OSErr err);
} ToolsCommitOps;

static Boolean commit_tools_receipt_and_notify(const WizardManifest *m,
                                               const char *display_sig,
                                               Boolean ran_any,
                                               Boolean installed_any,
                                               Boolean had_failure,
                                               Boolean stopped_early,
                                               const ToolsCommitOps *ops)
{
    if (!m || !ops || !ops->publish_fn || !ran_any || had_failure ||
        stopped_early || m->disc_version <= 0) {
        return false;
    }
    OSErr receipt_err = ops->publish_fn(m->disc_version, m->tools_digest, display_sig);
    if (receipt_err != 0) {
        if (ops->alert_fn) ops->alert_fn(receipt_err);
        return false;
    }
    if (installed_any && ops->emit_fn) {
        return ops->emit_fn((unsigned long)m->disc_version, false, false);
    }
    return true;
}

#ifndef SETUP_GUEST_TOOLS_HOST_TEST

static OSErr get_self_parent(short *out_vref, long *out_par_id, Boolean *first_start)
{
    ProcessSerialNumber me = {0, kCurrentProcess};
    ProcessInfoRec info;
    FSSpec self;
    OSErr err;

    memset(&info, 0, sizeof info);
    info.processInfoLength = sizeof info;
    info.processAppSpec = &self;
    err = GetProcessInformation(&me, &info);
    if (err != noErr) return err;
    *out_vref = self.vRefNum;
    *out_par_id = self.parID;
    /* The hidden QuickTime entry is a copy of the manual launcher. This
     * only narrows the initial selection, never grants install permission. */
    *first_start = self.name[0] == 11 && !memcmp(self.name + 1, "Start Setup", 11);
    return noErr;
}

static void apply_applicability_hints(WizardManifest *m, Boolean first_start)
{
    Boolean checked_ca = false;
    Boolean ca_ready = false;
    int i;

    for (i = 0; i < m->count; i++) {
        WizardItem *item = &m->items[i];
        item->ca_not_ready = false;
        if (strcmp(item->applies_when, "sheepssl-on") == 0) {
            if (!checked_ca) {
                ca_ready = gt_query_sheepssl_effective();
                checked_ca = true;
            }
            if (!ca_ready) {
                item->checked = false;
                item->ca_not_ready = true;
                continue;
            }
        }
        item->checked = item->default_checked;
        /* Diagnostics are useful on demand, but require a configured network
         * or shared folder which may not exist immediately after setup. */
        if (first_start && (!strcmp(item->id, "network-check") ||
                            !strcmp(item->id, "shared-folder-helper")))
            item->checked = false;
    }
}

/* Scrollable Appearance list box layout fitting 640 x 480 cleanly across
 * Choose, Review, and Results pages for up to kMaxWizardItemsCap entries. */
enum {
    kChoose,
    kReview,
    kResults,
    kWidth = 564,
    kListTop = 67,
    kScrollBarProc = 16,
    kScrollBarThumbPart = 129
};
extern pascal SInt32 DrawThemePrimaryGroup(const Rect *, UInt32);
extern pascal SInt32 DrawThemeFocusRect(const Rect *, Boolean);
extern pascal OSStatus DrawThemeListBoxFrame(const Rect *, UInt32);

typedef struct {
    WindowPtr window;
    ControlHandle primary, secondary, back, defaults, clear, scrollbar;
    ControlHandle row_ctrls[kMaxVisibleChooseRows];
    WizardManifest *manifest;
    short page, cursor, top_row, visible_rows, max_review_rows;
    short stride, rowHeight, bottom, firstRow, listBottom, choiceBottom;
    Boolean active, stopped, restart;
} SetupView;

static void caption(short x, short y, short w, short h, const char *text, Boolean large)
{
    Rect r = {y, x, y+h, x+w};
    UseThemeFont(large ? kThemeSystemFont : kThemeSmallSystemFont, kSmSystemScript);
    TETextBox((Ptr)text, (long)strlen(text), &r, kTeJustLeft);
}

static int selected_count(const SetupView *v)
{
    int n = 0;
    for (int i = 0; i < v->manifest->count; i++)
        if (v->manifest->items[i].checked) n++;
    return n;
}

static Boolean choose_has_scrollbar(const SetupView *v)
{
    return v->manifest->count > v->visible_rows;
}

static Boolean review_has_scrollbar(const SetupView *v)
{
    return selected_count(v) > v->max_review_rows;
}

static const char *outcome_name(const WizardItem *item)
{
    switch (item->outcome) {
        case kOutcomeRan: return "Unconfirmed";
        case kInstalled: return "Installed";
        case kRemoved: return "Removed";
        case kCanceled: return "Canceled";
        case kChildError: return "Failed";
        case kOutcomeFailed: return "Could not open";
        default: return "Skipped";
    }
}

/* The resource compiler and the lookup table share one mapping. The
 * three wizard-only icons below are defined in setup_guest_tools.r. */
static void tool_icon(const WizardItem *item, short x, short y)
{
    static const struct { const char *name; short resource; } ids[] = {
#include "wizard_icons.inc"
        {"sheepstation-printer", 209}, {"hibernate", 210}, {"webcam", 211}, {"pointer", 213}
    };
    Rect r = {y, x, y+16, x+16};
    for (unsigned i = 0; i < sizeof ids / sizeof ids[0]; i++) {
        if (!strcmp(item->id, ids[i].name) && PlotIconID(&r, 0, 0, ids[i].resource) == noErr)
            return;
    }
    PlotIconID(&r, 0, 0, 128);
}

/* Static labels, not sort buttons. The order is the actual launch order. */
static void heading(short left, short right, short top, const char *title)
{
    RGBColor shadow = {0x8888, 0x8888, 0x8888};
    ForeColor(whiteColor);
    MoveTo(left, top+16); LineTo(left, top); LineTo(right-1, top);
    RGBForeColor(&shadow);
    MoveTo(right-1, top); LineTo(right-1, top+16); LineTo(left, top+16);
    ForeColor(blackColor);
    UseThemeFont(kThemeSmallSystemFont, kSmSystemScript);
    MoveTo(left+7, top+12);
    DrawText((Ptr)title, 0, (short)strlen(title));
}

static void draw_setup(const SetupView *v)
{
    const WizardManifest *m = v->manifest;
    const WizardItem *focus = &m->items[v->cursor];
    int selected = selected_count(v);
    char text[144];
    Rect icon = {11, 17, 43, 49};
    if (v->page == kChoose) OffsetRect(&icon, 0, -8);
    Boolean choosing = v->page == kChoose;
    Rect list = {choosing ? v->firstRow-20 : 56, 16,
                 choosing ? v->listBottom : v->bottom, kWidth-16};
    UInt32 state = v->active ? 1 : 0;
    ForeColor(blackColor);
    PlotIconID(&icon, 0, 0, 128);
    caption(60, 10, 360, 18, v->page == kChoose ? "Choose Guest Tools" :
            v->page == kReview ? "Review your choices" :
            v->stopped ? "Setup stopped" : "Setup results", true);
    if (!choosing) caption(60, 29, 484, 16,
            v->page == kReview ? "Tools will open in this order. Each may ask you to confirm changes." :
            "Unconfirmed means the tool did not report a result.", false);
    snprintf(text, sizeof text, "Guest Tools %ld", m->disc_version);
    caption(453, 12, 96, 16, text, false);
    if (!choosing) DrawThemePrimaryGroup(&list, state);

    if (v->page == kChoose) {
        Boolean has_scroll = choose_has_scrollbar(v);
        short body_right = has_scroll ? (short)(list.right - 16) : (short)(list.right - 1);
        Rect pane = {v->listBottom+8, 16, v->bottom, kWidth-16};
        DrawThemePrimaryGroup(&pane, state);
        DrawThemeListBoxFrame(&list, state);
        heading(16, 63, list.top, "Run");
        heading(63, 374, list.top, "Guest Tool");
        heading(374, has_scroll ? (short)(kWidth - 32) : (short)(kWidth - 16), list.top, "During Setup");
        if (has_scroll) heading((short)(kWidth - 32), (short)(kWidth - 16), list.top, "");

        RGBColor saved;
        GetBackColor(&saved);
        BackColor(whiteColor);
        Rect body = {list.top + 17, list.left + 1, list.bottom - 1, body_right};
        EraseRect(&body);

        RgnHandle saved_clip = NewRgn();
        if (saved_clip) GetClip(saved_clip);
        ClipRect(&body);

        for (int r = 0; r < v->visible_rows && (v->top_row + r) < m->count; r++) {
            int idx = v->top_row + r;
            const WizardItem *item = &m->items[idx];
            short top = (short)(v->firstRow + r * v->rowHeight);
            tool_icon(item, 65, top+1);
            caption(87, top, has_scroll ? 269 : 285, 17, item->name, true);
            caption(383, top+2, has_scroll ? 132 : 154, 15, item->ca_not_ready ? "SheepSSL is off" :
                    item->mode == kModeInteractive ? "Follow the prompts" :
                    (!strcmp(item->id, "hibernate") || !strcmp(item->id, "webcam") ||
                     !strcmp(item->id, "pointer")) ?
                    "May require restart" : "", false);
        }
        /* TextEdit erases its text boxes, including adjacent focus edges. */
        if (v->cursor >= v->top_row && v->cursor < v->top_row + v->visible_rows) {
            short y = (short)(v->firstRow + (v->cursor - v->top_row) * v->rowHeight);
            Rect ring = {y+1, 48, y+15, has_scroll ? (short)(kWidth - 36) : (short)(kWidth - 24)};
            DrawThemeFocusRect(&ring, v->active);
        }
        if (saved_clip) {
            SetClip(saved_clip);
            DisposeRgn(saved_clip);
        }

        RGBBackColor(&saved);
        caption(28, pane.top+5, 510, 17, focus->name, true);
        caption(28, pane.top+24, 510, 28, focus->summary, false);
        snprintf(text, sizeof text, "Open later from the %s folder on the disc.", focus->folder);
        caption(28, pane.bottom-18, 510, 16, focus->ca_not_ready ?
                "SheepSSL is off. Turn on SheepSSL in Networking." :
                focus->mode == kModeInteractive ?
                "Return to Setup to continue or skip this tool." : text, false);
    } else {
        Boolean has_scroll = review_has_scrollbar(v);
        Rect body = {58, 18, v->bottom - 2, has_scroll ? (short)(kWidth - 36) : (short)(kWidth - 18)};
        RgnHandle saved_clip = NewRgn();
        if (saved_clip) GetClip(saved_clip);
        ClipRect(&body);

        int sel_idx = 0;
        int drawn = 0;
        for (int i = 0; i < m->count; i++) {
            const WizardItem *item = &m->items[i];
            if (!item->checked) continue;
            if (sel_idx >= v->top_row && drawn < v->max_review_rows) {
                short y = (short)(kListTop + drawn * v->stride);
                snprintf(text, sizeof text, "%d.", sel_idx + 1);
                caption(30, y+2, 26, 16, text, false);
                tool_icon(item, 55, y+1);
                caption(78, y, has_scroll ? 263 : 279, 18, item->name, true);
                caption(366, y+2, has_scroll ? 148 : 170, 16, v->page == kResults ? outcome_name(item) :
                        item->ca_not_ready ? "SheepSSL is off" :
                        item->mode == kModeInteractive ? "Follow the prompts" : "Wait for tool to close", false);
                drawn++;
            }
            sel_idx++;
        }
        if (saved_clip) {
            SetClip(saved_clip);
            DisposeRgn(saved_clip);
        }
    }
    if (v->page == kResults)
        caption(18, v->bottom+16, 317, 32, v->restart ?
                "Restart once to apply changes." : "You can open tools again from the disc.", false);
    else {
        snprintf(text, sizeof text, "%d of %d selected", selected, m->count);
        caption(18, v->bottom+18, 126, 18, text, false);
    }
}

static void sync_choose_checkboxes(SetupView *v)
{
    for (int r = 0; r < v->visible_rows; r++) {
        ControlHandle cb = v->row_ctrls[r];
        int idx = v->top_row + r;
        if (!cb) continue;
        if (v->page == kChoose && idx < v->manifest->count) {
            SetControlValue(cb, v->manifest->items[idx].checked ? 1 : 0);
            ShowControl(cb);
        } else {
            HideControl(cb);
        }
    }
}

static void clamp_top_row(SetupView *v)
{
    short max_top = 0;
    if (v->page == kChoose) {
        max_top = (short)(v->manifest->count - v->visible_rows);
    } else {
        max_top = (short)(selected_count(v) - v->max_review_rows);
    }
    if (max_top < 0) max_top = 0;
    if (v->top_row < 0) v->top_row = 0;
    if (v->top_row > max_top) v->top_row = max_top;
}

static void ensure_cursor_visible(SetupView *v)
{
    if (v->page != kChoose) return;
    if (v->cursor < 0) v->cursor = 0;
    if (v->cursor >= v->manifest->count) v->cursor = (short)(v->manifest->count - 1);
    if (v->cursor < v->top_row) v->top_row = v->cursor;
    if (v->cursor >= v->top_row + v->visible_rows) {
        v->top_row = (short)(v->cursor - v->visible_rows + 1);
    }
    clamp_top_row(v);
}

static SetupView *g_scroll_view = NULL;

static pascal void scroll_action_proc(ControlHandle ctrl, ControlPartCode part)
{
    SetupView *v = g_scroll_view;
    short max_val;
    short page_step;
    short next;
    if (v == NULL || ctrl != v->scrollbar) return;
    max_val = GetControlMaximum(ctrl);
    page_step = (v->page == kChoose) ? (v->visible_rows > 1 ? v->visible_rows - 1 : 1)
                                     : (v->max_review_rows > 1 ? v->max_review_rows - 1 : 1);
    next = v->top_row;
    if (part == 20 /* kControlUpButtonPart */) next--;
    else if (part == 21 /* kControlDownButtonPart */) next++;
    else if (part == 22 /* kControlPageUpPart */) next -= page_step;
    else if (part == 23 /* kControlPageDownPart */) next += page_step;
    else return;
    if (next < 0) next = 0;
    if (next > max_val) next = max_val;
    if (next != v->top_row) {
        v->top_row = next;
        SetControlValue(ctrl, next);
        if (v->page == kChoose) sync_choose_checkboxes(v);
        SetPort(v->window);
        draw_setup(v);
        Draw1Control(ctrl);
    }
}

static void refresh_setup(SetupView *v)
{
    Boolean choose = v->page == kChoose;
    Boolean results = v->page == kResults;
    SetPort(v->window);
    short bottom = v->choiceBottom;
    if (!choose) {
        int rows = selected_count(v);
        int shown = rows < 2 ? 2 : (rows > v->max_review_rows ? v->max_review_rows : rows);
        bottom = (short)(kListTop + shown * v->stride + 10);
    }
    if (bottom != v->bottom) {
        // Keep short runs compact. Move the controls together so Back can
        // restore the full list without losing any of the user's choices.
        v->bottom = bottom;
        SizeWindow(v->window, kWidth, bottom+49, true);
        if (!results) MoveControl(v->back, 240, bottom+13);
        MoveControl(v->secondary, 344, bottom+13);
        MoveControl(v->primary, 448, bottom+13);
    }
    clamp_top_row(v);
    sync_choose_checkboxes(v);
    if (v->scrollbar) {
        Boolean need_sb = choose ? choose_has_scrollbar(v) : review_has_scrollbar(v);
        if (need_sb) {
            short max_val = choose ? (short)(v->manifest->count - v->visible_rows)
                                   : (short)(selected_count(v) - v->max_review_rows);
            if (choose) {
                MoveControl(v->scrollbar, kWidth - 32, v->firstRow - 3);
                SizeControl(v->scrollbar, 16, v->listBottom - (v->firstRow - 3));
            } else {
                MoveControl(v->scrollbar, kWidth - 34, 58);
                SizeControl(v->scrollbar, 16, v->bottom - 60);
            }
            SetControlMaximum(v->scrollbar, max_val);
            SetControlValue(v->scrollbar, v->top_row);
            ShowControl(v->scrollbar);
        } else {
            HideControl(v->scrollbar);
        }
    }
    if (choose) {
        ShowControl(v->defaults);
        ShowControl(v->clear);
    } else if (!results) {
        HideControl(v->defaults);
        HideControl(v->clear);
    }
    ShowControl(v->primary);
    if (v->page == kReview) ShowControl(v->back); else if (!results) HideControl(v->back);
    if (!results || v->restart) ShowControl(v->secondary); else HideControl(v->secondary);
    HiliteControl(v->primary, choose && !selected_count(v) ? 255 : 0);
    SetControlTitle(v->primary, (ConstStringPtr)(choose ? "\pReview..." :
        !results ? "\pRun Tools" : v->restart ? "\pLater" : "\pDone"));
    InvalRect(&v->window->portRect);
}

static ControlHandle setup_button(WindowPtr win, short x, short y, short width, ConstStringPtr title)
{
    Rect r = {y, x, y+22, x+width};
    return NewControl(win, &r, title, false, 0, 0, 1, pushButProc, 0);
}

static Boolean awaiting, quit_requested;

static pascal OSErr quit_setup(const AppleEvent *event, AppleEvent *reply, long refcon)
{
    (void)event; (void)reply; (void)refcon;
    /* Finder may quit the wizard during shutdown. Never approve a pending
     * selection or initiate a second restart, or abandon an active child. */
    if (awaiting) return userCanceledErr;
    quit_requested = true;
    return noErr;
}

/* True means run the reviewed selection, or an explicit mouse click on
 * Restart on the results page. Return always means Later on that page. */
static Boolean run_setup(WizardManifest *m, Boolean results, Boolean stopped, Boolean restart)
{
    const Rect scr = qd.screenBits.bounds;
    short scr_h = (short)(scr.bottom - scr.top);
    short max_choose = (scr_h >= 480) ? kMaxVisibleChooseRows : 10;
    SetupView view = {0}, *v = &view;
    ControlActionUPP scroll_upp = NULL;
    if (max_choose < 4) max_choose = 4;
    v->manifest = m;
    v->page = results ? kResults : kChoose;
    v->active = true;
    v->restart = restart;
    v->stopped = stopped;
    v->visible_rows = (short)(m->count < max_choose ? m->count : max_choose);
    if (v->visible_rows < 1) v->visible_rows = 1;
    v->max_review_rows = (scr_h >= 480) ? kMaxVisibleReviewRows : 10;
    v->stride = 22;
    v->rowHeight = 18;
    v->firstRow = 59;
    v->listBottom = (short)(v->firstRow + v->visible_rows * v->rowHeight + 4);
    v->choiceBottom = v->bottom = (short)(v->listBottom + 80);
    short height = (short)(v->bottom + 49);
    short x = (short)(scr.left + (scr.right - scr.left - kWidth) / 2);
    short y = (short)(scr.top + 42 + (scr.bottom - scr.top - height - 64) / 2);
    if (y < scr.top + 44) y = (short)(scr.top + 44);
    Rect bounds = {y, x, (short)(y + height), (short)(x + kWidth)};
    /* On 9.2.2 a frontmost movableDBoxProc suppressed the Power-key
     * confirmation before Finder could send Quit. Keep the wizard modeless
     * even on the results screen with Restart available. */
    WindowPtr win = NewCWindow(NULL, &bounds, "\pSetup Guest Tools", false,
                                noGrowDocProc, (WindowPtr)-1L, false, 0);
    if (!win) goto failed;
    v->window = win;
    SetPort(win);
    SetThemeWindowBackground(win, kThemeBrushDialogBackgroundActive, false);
    ControlHandle root_ctrl = NULL;
    if (CreateRootControl(win, &root_ctrl) != noErr) goto failed;
    if (!results) {
        for (int i = 0; i < m->count; i++) {
            m->items[i].initial_checked = m->items[i].checked;
        }
        for (int r = 0; r < v->visible_rows; r++) {
            short top = (short)(v->firstRow + v->rowHeight * r);
            Rect cr = {top, 26, (short)(top + v->rowHeight), 46};
            v->row_ctrls[r] = NewControl(win, &cr, "\p", false, 0, 0, 1, checkBoxProc, r);
            if (!v->row_ctrls[r]) goto failed;
        }
    }
    {
        Rect sr = {v->firstRow - 3, kWidth - 32, v->listBottom, kWidth - 16};
        v->scrollbar = NewControl(win, &sr, "\p", false, 0, 0, 0, kScrollBarProc, 0);
        if (!v->scrollbar) goto failed;
    }
    scroll_upp = NewControlActionUPP(scroll_action_proc);
    short buttons = (short)(v->bottom + 13);
    if (!results) {
        v->defaults = setup_button(win, 133, buttons, 100, "\pDefaults");
        v->clear = setup_button(win, 243, buttons, 86, "\pClear All");
        v->back = setup_button(win, 240, buttons, 88, "\pBack");
        if (!v->back || !v->defaults || !v->clear) goto failed;
    }
    v->secondary = setup_button(win, 344, buttons, 92, results ? "\pRestart" : "\pCancel");
    v->primary = setup_button(win, 448, buttons, 100, "\pReview...");
    if (!v->primary || !v->secondary) goto failed;
    Boolean is_default = true;
    SetControlData(v->primary, kControlEntireControl, kControlPushButtonDefaultTag,
                   sizeof is_default, &is_default);
    refresh_setup(v);
    ShowWindow(win);
    SelectWindow(win);
    Boolean accepted = false, done = false;
    while (!done) {
        EventRecord ev;
        ControlHandle pressed = NULL;
        if (!WaitNextEvent(everyEvent, &ev, 30, NULL)) continue;
        switch (ev.what) {
            case kHighLevelEvent:
                AEProcessAppleEvent(&ev);
                if (quit_requested) done = true;
                break;
            case mouseDown: {
                WindowPtr hit_win = NULL;
                short part = FindWindow(ev.where, &hit_win);
                if (part == inMenuBar) {
                    long choice = MenuSelect(ev.where);
                    short menu_id = (short)(((unsigned long)choice >> 16) & 0xFFFFUL);
                    short menu_item = (short)((unsigned long)choice & 0xFFFFUL);
                    if (menu_id == 128 && menu_item > 0) {
                        MenuHandle apple_menu = GetMenuHandle(128);
                        if (apple_menu != NULL) {
                            Str255 item_name;
                            GetMenuItemText(apple_menu, menu_item, item_name);
                            OpenDeskAcc(item_name);
                            SetPort(win);
                        }
                    }
                    HiliteMenu(0);
                } else if (part == inDrag && hit_win == win) {
                    Rect drag_bounds = qd.screenBits.bounds;
                    InsetRect(&drag_bounds, 4, 4);
                    DragWindow(win, ev.where, &drag_bounds);
                } else if (part == inContent && hit_win == win) {
                    Point local_pt = ev.where;
                    ControlHandle ctrl = NULL;
                    short cpart;
                    SetPort(win);
                    GlobalToLocal(&local_pt);
                    cpart = FindControl(local_pt, win, &ctrl);
                    if (ctrl == v->scrollbar && cpart) {
                        if (cpart == kScrollBarThumbPart) {
                            if (TrackControl(ctrl, local_pt, NULL)) {
                                v->top_row = GetControlValue(ctrl);
                                refresh_setup(v);
                            }
                        } else {
                            g_scroll_view = v;
                            (void)TrackControl(ctrl, local_pt, scroll_upp);
                            g_scroll_view = NULL;
                            v->top_row = GetControlValue(ctrl);
                            refresh_setup(v);
                        }
                    } else if (ctrl && cpart && TrackControl(ctrl, local_pt, NULL)) {
                        pressed = ctrl;
                    } else if (!ctrl && v->page == kChoose) {
                        short row_right = choose_has_scrollbar(v) ? (short)(kWidth - 32) : (short)(kWidth - 24);
                        short rows_bottom = (short)(v->firstRow + v->visible_rows * v->rowHeight);
                        if (local_pt.h >= 48 && local_pt.h < row_right &&
                            local_pt.v >= v->firstRow && local_pt.v < rows_bottom) {
                            /* Reading a row must never opt into installing it. */
                            int idx = v->top_row + (local_pt.v - v->firstRow) / v->rowHeight;
                            if (idx >= 0 && idx < m->count) {
                                v->cursor = (short)idx;
                                InvalRect(&win->portRect);
                            }
                        }
                    }
                }
                break;
            }
            case keyDown:
            case autoKey: {
                unsigned char ch = (unsigned char)(ev.message & charCodeMask);
                if (ch == 0x1B || (ch == '.' && (ev.modifiers & cmdKey))) {
                    if (ev.what == keyDown) done = true;
                } else if (ch == 13 || ch == 3) {
                    if (ev.what == keyDown && selected_count(v)) pressed = v->primary;
                } else if (v->page == kChoose && !(ev.modifiers & cmdKey)) {
                    if (ch == ' ' && ev.what == keyDown) {
                        ensure_cursor_visible(v);
                        m->items[v->cursor].checked = !m->items[v->cursor].checked;
                        refresh_setup(v);
                    } else if (ch == 30 || ch == 31) {
                        if (ch == 30) v->cursor = (short)((v->cursor + m->count - 1) % m->count);
                        else v->cursor = (short)((v->cursor + 1) % m->count);
                        ensure_cursor_visible(v);
                        refresh_setup(v);
                    } else if (ch == 11 || ch == 12) {
                        short step = v->visible_rows > 1 ? (short)(v->visible_rows - 1) : 1;
                        v->cursor = (short)(ch == 11 ? v->cursor - step : v->cursor + step);
                        if (v->cursor < 0) v->cursor = 0;
                        if (v->cursor >= m->count) v->cursor = (short)(m->count - 1);
                        ensure_cursor_visible(v);
                        refresh_setup(v);
                    } else if (ch == 1 || ch == 4) {
                        v->cursor = (short)(ch == 1 ? 0 : m->count - 1);
                        ensure_cursor_visible(v);
                        refresh_setup(v);
                    }
                } else if (v->page == kReview && ch == 28) {
                    pressed = v->back;
                } else if (v->page != kChoose && !(ev.modifiers & cmdKey)) {
                    if (ch == 30 || ch == 31 || ch == 11 || ch == 12) {
                        short step = (ch == 11 || ch == 12)
                            ? (v->max_review_rows > 1 ? (short)(v->max_review_rows - 1) : 1)
                            : 1;
                        v->top_row = (short)((ch == 30 || ch == 11) ? v->top_row - step : v->top_row + step);
                        clamp_top_row(v);
                        refresh_setup(v);
                    }
                }
                break;
            }
            case updateEvt:
                if ((WindowPtr)ev.message == win) {
                    BeginUpdate(win);
                    SetPort(win);
                    EraseRect(&win->portRect);
                    draw_setup(v);
                    UpdateControls(win, win->visRgn);
                    EndUpdate(win);
                }
                break;
            case activateEvt:
                if ((WindowPtr)ev.message == win) {
                    v->active = (ev.modifiers & activeFlag) != 0;
                    SetPort(win);
                    SetThemeWindowBackground(win, v->active ? kThemeBrushDialogBackgroundActive :
                                             kThemeBrushDialogBackgroundInactive, true);
                    if (root_ctrl) {
                        if (v->active) ActivateControl(root_ctrl);
                        else DeactivateControl(root_ctrl);
                    }
                    if (v->active) refresh_setup(v);
                }
                break;
        }
        if (!pressed) continue;
        if (pressed == v->primary) {
            if (v->page == kChoose && selected_count(v)) {
                v->page = kReview;
                v->top_row = 0;
            } else if (v->page != kChoose) {
                accepted = v->page == kReview;
                done = true;
            }
        } else if (pressed == v->secondary) {
            accepted = results && restart;
            done = true;
        } else if (pressed == v->back) {
            v->page = kChoose;
            ensure_cursor_visible(v);
        } else if (pressed == v->defaults || pressed == v->clear) {
            for (int i = 0; i < m->count; i++) {
                m->items[i].checked = (pressed == v->defaults) && m->items[i].initial_checked;
            }
        } else if (v->page == kChoose) {
            for (int r = 0; r < v->visible_rows; r++) {
                if (pressed == v->row_ctrls[r]) {
                    int idx = v->top_row + r;
                    if (idx < m->count) {
                        v->cursor = (short)idx;
                        m->items[idx].checked = !m->items[idx].checked;
                    }
                    break;
                }
            }
        }
        if (!done) refresh_setup(v);
    }
    if (scroll_upp) DisposeControlActionUPP(scroll_upp);
    DisposeWindow(win);
    return accepted;
failed:
    if (scroll_upp) DisposeControlActionUPP(scroll_upp);
    if (win) DisposeWindow(win);
    if (results) {
        gt_alert(kAlertCautionAlert, "\pNot enough memory to show setup results.",
                 restart ? "\pSave your work, then choose Restart from the Finder's Special menu."
                         : "\pCheck the tools you ran before repeating setup.");
        return false;
    }
    gt_alert(kAlertStopAlert, "\pNot enough memory to display Guest Tools.",
             "\pClose other applications and try again.");
    return false;
}

static void bring_self_to_front(void)
{
    ProcessSerialNumber me = {0, kCurrentProcess};
    SetFrontProcess(&me);
}

static WaitResult prompt_stop_waiting(const char *item_name, Boolean timed_out)
{
    char msg_c[128];
    char expl_c[200];
    Str255 msg_p;
    Str255 expl_p;
    AlertStdAlertParamRec p;
    SInt16 item = 0;

    bring_self_to_front();
    snprintf(msg_c, sizeof msg_c,
             timed_out ? "\"%s\" is still open." : "Stop waiting for \"%s\"?",
             item_name);
    snprintf(expl_c, sizeof expl_c,
             "You can keep waiting for it to finish, skip waiting and move on, or stop the wizard. "
             "The running tool will not be closed.");
    gt_cstr_to_pstr(msg_c, msg_p);
    gt_cstr_to_pstr(expl_c, expl_p);

    memset(&p, 0, sizeof p);
    p.movable = true;
    p.defaultText = (ConstStringPtr) "\pKeep Waiting";
    p.otherText = (ConstStringPtr) "\pSkip Waiting";
    p.cancelText = (ConstStringPtr) "\pStop Wizard";
    p.defaultButton = kAlertStdAlertOKButton;
    p.cancelButton = kAlertStdAlertCancelButton;
    p.position = kWindowDefaultPosition;
    if (StandardAlert(kAlertNoteAlert, msg_p, expl_p, &p, &item) != noErr) {
        return kWaitSkipped;
    }
    if (item == kAlertStdAlertOKButton) return kWaitFinished; /* caller keeps waiting */
    if (item == kAlertStdAlertOtherButton) return kWaitSkipped;
    return kWaitStopWizard;
}

/* Completion alone says nothing about cancellation or a failed copy. Only a
 * confirmed change from the child being awaited earns a single final offer. */
static Boolean restart_pending;
static ProcessSerialNumber awaited;
static ItemOutcome reported;
static pascal OSErr note_restart(const AppleEvent *event, AppleEvent *reply, long refcon)
{
    ProcessSerialNumber sender;
    DescType type;
    Size size;
    long ack = 1;
    if (!awaiting || AEGetAttributePtr((AppleEvent *)event, keyAddressAttr, typeProcessSerialNumber, &type,
                          &sender, sizeof sender, &size) != noErr ||
        size != sizeof sender || sender.highLongOfPSN != awaited.highLongOfPSN ||
        sender.lowLongOfPSN != awaited.lowLongOfPSN)
        return errAEEventNotHandled;
    if (refcon) {
        if (reported != kOutcomeRan) return errAEEventNotHandled;
        reported = (ItemOutcome)refcon;
    }
    if (!refcon || refcon == kInstalled || refcon == kRemoved)
        restart_pending = true;
    return AEPutParamPtr(reply, keyDirectObject, 'long', &ack, sizeof ack);
}

static void request_finder_restart(void)
{
    OSType finder = 'MACS';
    AEAddressDesc target = {typeNull, NULL};
    AppleEvent event = {typeNull, NULL}, reply = {typeNull, NULL};
    OSErr err;
    err = AECreateDesc(typeApplSignature, &finder, sizeof finder, &target);
    if (!err) err = AECreateAppleEvent('FNDR', 'rest', &target, kAutoGenerateReturnID,
                                      kAnyTransactionID, &event);
    if (!err) err = AESend(&event, &reply, kAENoReply, kAENormalPriority, kAEDefaultTimeout, NULL, NULL);
    AEDisposeDesc(&reply);
    AEDisposeDesc(&event);
    AEDisposeDesc(&target);
    if (err) gt_alert(kAlertCautionAlert, "\pCould not ask Finder to restart.",
                      "\pChoose Restart from the Finder's Special menu when ready.");
}

static WaitResult wait_for_child(ProcessSerialNumber child_psn, const char *item_name)
{
    reported = kOutcomeRan;
    awaited = child_psn;
    awaiting = true;
    unsigned long next_prompt = TickCount() + 60UL * 60UL; /* 60 seconds */

    for (;;) {
        EventRecord ev;
        ProcessInfoRec pinfo;
        Boolean should_prompt = false;
        Boolean timed_out = false;

        memset(&pinfo, 0, sizeof pinfo);
        pinfo.processInfoLength = sizeof pinfo;
        if (GetProcessInformation(&child_psn, &pinfo) != noErr) {
            return kWaitFinished;
        }
        if (WaitNextEvent(everyEvent, &ev, 10, NULL)) {
            if (ev.what == kHighLevelEvent) AEProcessAppleEvent(&ev);
            if (ev.what == keyDown || ev.what == autoKey) {
                unsigned char ch = (unsigned char)(ev.message & charCodeMask);
                if (ch == 0x1B || (ch == '.' && (ev.modifiers & cmdKey) != 0)) {
                    should_prompt = true;
                }
            }
        }
        if (!should_prompt && (long)(TickCount() - next_prompt) >= 0) {
            should_prompt = true;
            timed_out = true;
        }
        if (should_prompt) {
            WaitResult wr = prompt_stop_waiting(item_name, timed_out);
            if (wr != kWaitFinished) return wr;
            /* prompt_stop_waiting brought Setup Guest Tools forward; return focus to the child. */
            SetFrontProcess(&child_psn);
            next_prompt = TickCount() + 60UL * 60UL;
        }
    }
}

static OSErr launch_component_entry(short root_vref, long root_dir, const WizardItem *item,
                                    ProcessSerialNumber *out_psn, Boolean *out_is_appl)
{
    char path[128];
    Str255 ppath;
    FSSpec spec;
    FInfo finfo;
    OSErr err;

    *out_is_appl = false;
    memset(out_psn, 0, sizeof *out_psn);

    snprintf(path, sizeof path, ":%s:%s", item->folder, item->entry);
    gt_cstr_to_pstr(path, ppath);
    err = FSMakeFSSpec(root_vref, root_dir, ppath, &spec);
    if (err != noErr) return err;

    err = FSpGetFInfo(&spec, &finfo);
    if (err != noErr) return err;

    if (finfo.fdType == 'APPL') {
        LaunchParamBlockRec lp;
        memset(&lp, 0, sizeof lp);
        lp.launchBlockID = extendedBlock;
        lp.launchEPBLength = extendedBlockLen;
        lp.launchControlFlags = launchContinue | launchNoFileFlags;
        lp.launchAppSpec = &spec;
        err = LaunchApplication(&lp);
        if (err == noErr) {
            *out_psn = lp.launchProcessSN;
            *out_is_appl = true;
        }
        return err;
    }

    return gt_open_in_finder(&spec);
}

static SInt16 prompt_interactive_step(const char *item_name)
{
    char msg_c[128];
    char expl_c[220];
    Str255 msg_p;
    Str255 expl_p;
    AlertStdAlertParamRec p;
    SInt16 item = 0;

    snprintf(msg_c, sizeof msg_c, "Finish \"%s\" when ready.", item_name);
    snprintf(expl_c, sizeof expl_c,
             "Complete any steps in \"%s\" (or the window it opened), then click Next to "
             "continue, Skip / Ignore to mark it skipped, or Stop Wizard to end setup.",
             item_name);
    gt_cstr_to_pstr(msg_c, msg_p);
    gt_cstr_to_pstr(expl_c, expl_p);

    memset(&p, 0, sizeof p);
    p.movable = true;
    p.defaultText = (ConstStringPtr) "\pNext";
    p.otherText = (ConstStringPtr) "\pSkip / Ignore";
    p.cancelText = (ConstStringPtr) "\pStop Wizard";
    p.defaultButton = kAlertStdAlertOKButton;
    p.cancelButton = kAlertStdAlertCancelButton;
    p.position = kWindowDefaultPosition;
    if (StandardAlert(kAlertNoteAlert, msg_p, expl_p, &p, &item) != noErr) {
        return kAlertStdAlertCancelButton;
    }
    return item;
}

#define TOOLS_RECEIPT_FILENAME_PSTR "\pSheepStation Tools Receipt"
#define TOOLS_RECEIPT_TMP_PSTR "\pSheepStation Tools Receipt.tmp"

enum {
    kGtOnSystemDisk = -32768,
    kGtDontCreateFolder = false,
    kGtCreateFolder = true,
    kGtDirectoryAttr = 0x10
};

typedef struct {
    short vref;
    long dir_id;
    Boolean valid;
} GtFolderLoc;

static Boolean find_extensions_disabled_folder(GtFolderLoc *out)
{
    short vref = 0;
    long dir_id = 0;
    short sys_vref = 0;
    long sys_dir = 0;
    short idx;

    memset(out, 0, sizeof *out);
    if (FindFolder(kGtOnSystemDisk, 'extD', kGtDontCreateFolder, &vref, &dir_id) == noErr) {
        out->vref = vref;
        out->dir_id = dir_id;
        out->valid = true;
        return true;
    }
    if (FindFolder(kGtOnSystemDisk, kSystemFolderType, kGtDontCreateFolder,
                   &sys_vref, &sys_dir) != noErr) {
        return false;
    }
    for (idx = 1;; idx++) {
        CInfoPBRec cpb;
        Str255 name;
        char cname[64];
        memset(&cpb, 0, sizeof cpb);
        name[0] = 0;
        cpb.dirInfo.ioVRefNum = sys_vref;
        cpb.dirInfo.ioDrDirID = sys_dir;
        cpb.dirInfo.ioNamePtr = name;
        cpb.dirInfo.ioFDirIndex = idx;
        if (PBGetCatInfoSync(&cpb) != noErr) break;
        if ((cpb.dirInfo.ioFlAttrib & kGtDirectoryAttr) == 0) continue;
        gt_pstr_to_cstr(name, cname, sizeof cname);
        if (is_localized_disabled_folder_name(cname)) {
            out->vref = sys_vref;
            out->dir_id = cpb.dirInfo.ioDrDirID;
            out->valid = true;
            return true;
        }
    }
    return false;
}

static Boolean file_in_folder(const GtFolderLoc *loc, ConstStr255Param name)
{
    FSSpec spec;
    FInfo info;
    if (!loc || !loc->valid) return false;
    return FSMakeFSSpec(loc->vref, loc->dir_id, name, &spec) == noErr &&
           FSpGetFInfo(&spec, &info) == noErr;
}

static Boolean ati_disabled_in_folder(const GtFolderLoc *ext_disabled)
{
    short idx;
    if (!ext_disabled || !ext_disabled->valid) return false;
    if (file_in_folder(ext_disabled, "\pATI Graphics Accelerator")) return true;
    for (idx = 1;; idx++) {
        CInfoPBRec cpb;
        Str255 name;
        memset(&cpb, 0, sizeof cpb);
        name[0] = 0;
        cpb.hFileInfo.ioVRefNum = ext_disabled->vref;
        cpb.hFileInfo.ioDirID = ext_disabled->dir_id;
        cpb.hFileInfo.ioNamePtr = name;
        cpb.hFileInfo.ioFDirIndex = idx;
        if (PBGetCatInfoSync(&cpb) != noErr) break;
        if ((cpb.hFileInfo.ioFlAttrib & kGtDirectoryAttr) != 0) continue;
        if (cpb.hFileInfo.ioFlFndrInfo.fdType == 'INIT' &&
            cpb.hFileInfo.ioFlFndrInfo.fdCreator == 'ATI ') {
            return true;
        }
    }
    return false;
}

static void compute_display_sig(char *out, size_t cap)
{
    GDHandle gd = GetDeviceList();
    GDHandle main_gd = GetMainDevice();
    int monitors = 0;
    long w = 0;
    long h = 0;
    short depth = 0;

    while (gd != NULL) {
        monitors++;
        gd = GetNextDevice(gd);
    }
    if (main_gd != NULL && *main_gd != NULL) {
        Rect r = (*main_gd)->gdRect;
        w = (long)(r.right - r.left);
        h = (long)(r.bottom - r.top);
        if ((*main_gd)->gdPMap != NULL && *((*main_gd)->gdPMap) != NULL) {
            depth = (*((*main_gd)->gdPMap))->pixelSize;
        }
    }
    snprintf(out, cap, "%ldx%ld@%d#%d", w, h, (int)depth, monitors);
}

static Boolean display_preferences_exists(void)
{
    short pref_vref = 0;
    long pref_dir = 0;
    FSSpec spec;
    FInfo info;
    if (FindFolder(kGtOnSystemDisk, kPreferencesFolderType, kGtDontCreateFolder,
                   &pref_vref, &pref_dir) != noErr) {
        return false;
    }
    return FSMakeFSSpec(pref_vref, pref_dir, "\pDisplay Preferences", &spec) == noErr &&
           FSpGetFInfo(&spec, &info) == noErr;
}

static void read_tools_receipt(ToolsReceipt *out)
{
    short pref_vref = 0;
    long pref_dir = 0;
    FSSpec spec;
    char buf[512];
    size_t len = 0;

    memset(out, 0, sizeof *out);
    if (FindFolder(kGtOnSystemDisk, kPreferencesFolderType, kGtDontCreateFolder,
                   &pref_vref, &pref_dir) != noErr) {
        return;
    }
    if (FSMakeFSSpec(pref_vref, pref_dir, TOOLS_RECEIPT_FILENAME_PSTR, &spec) != noErr) {
        return;
    }
    if (gt_read_file_text(&spec, buf, sizeof buf, &len) == noErr && len < sizeof buf) {
        if (!parse_tools_receipt(buf, len, out)) {
            memset(out, 0, sizeof *out);
        }
    }
}

static OSErr publish_tools_receipt_atomic(long disc_version, const char *tools_digest,
                                          const char *display_sig)
{
    short sys_vref = 0;
    long sys_dir = 0;
    short pref_vref = 0;
    long pref_dir = 0;
    FSSpec tmp_spec, dst_spec;
    char payload[512];
    size_t plen;
    short ref = 0;
    long count;
    OSErr err;

    plen = format_tools_receipt(payload, sizeof payload, disc_version, tools_digest, display_sig);
    if (plen == 0) return paramErr;

    if (FindFolder(kGtOnSystemDisk, kSystemFolderType, kGtDontCreateFolder,
                   &sys_vref, &sys_dir) == noErr) {
        (void)FlushVol(NULL, sys_vref);
    }

    err = FindFolder(kGtOnSystemDisk, kPreferencesFolderType, kGtCreateFolder,
                     &pref_vref, &pref_dir);
    if (err != noErr) return err;

    err = FSMakeFSSpec(pref_vref, pref_dir, TOOLS_RECEIPT_TMP_PSTR, &tmp_spec);
    if (err == noErr) (void)FSpDelete(&tmp_spec);
    else if (err != fnfErr) return err;

    err = FSpCreate(&tmp_spec, 'ttxt', 'TEXT', smSystemScript);
    if (err != noErr) return err;

    err = FSpOpenDF(&tmp_spec, fsWrPerm, &ref);
    if (err == noErr) {
        count = (long)plen;
        err = FSWrite(ref, &count, payload);
        if (err == noErr && count != (long)plen) err = ioErr;
        {
            OSErr cerr = FSClose(ref);
            if (err == noErr) err = cerr;
        }
    }
    if (err != noErr) {
        (void)FSpDelete(&tmp_spec);
        return err;
    }

    err = FlushVol(NULL, pref_vref);
    if (err != noErr) {
        (void)FSpDelete(&tmp_spec);
        return err;
    }

    err = FSMakeFSSpec(pref_vref, pref_dir, TOOLS_RECEIPT_FILENAME_PSTR, &dst_spec);
    if (err == noErr) {
        err = FSpDelete(&dst_spec);
        if (err != noErr) {
            (void)FSpDelete(&tmp_spec);
            return err;
        }
    } else if (err != fnfErr) {
        (void)FSpDelete(&tmp_spec);
        return err;
    }

    err = FSpRename(&tmp_spec, TOOLS_RECEIPT_FILENAME_PSTR);
    if (err != noErr) {
        (void)FSpDelete(&tmp_spec);
        return err;
    }
    return FlushVol(NULL, pref_vref);
}

static Boolean confirm_disabled_extension_override(const char *ext_name)
{
    char msg[128];
    char expl[200];
    Str255 msg_p, expl_p;
    snprintf(msg, sizeof msg, "\"%s\" is currently disabled.", ext_name);
    snprintf(expl, sizeof expl,
             "\"%s\" is in your Extensions (Disabled) folder. Keep it disabled, or run its installer anyway?",
             ext_name);
    gt_cstr_to_pstr(msg, msg_p);
    gt_cstr_to_pstr(expl, expl_p);
    return !gt_confirm(msg_p, expl_p, "\pKeep Disabled", "\pRun Anyway");
}

static void alert_receipt_error(OSErr err)
{
    char msg[180];
    Str255 msg_p;
    snprintf(msg, sizeof msg,
             "Could not save Guest Tools receipt (error %d).", (int)err);
    gt_cstr_to_pstr(msg, msg_p);
    gt_alert(kAlertCautionAlert,
             "\pGuest Tools could not record installation.",
             msg_p);
}

static Boolean valid_mode2_system(short volume, long system_dir)
{
    FSSpec system, file;
    short old, ref;
    Handle vers;
    Boolean ok;

    if (FSMakeFSSpec(volume, 2 /* kRoot */, "\p:System Folder:System", &system) != noErr ||
        system.parID != system_dir ||
        FSMakeFSSpec(volume, system_dir, "\pFinder", &file) != noErr ||
        FSMakeFSSpec(volume, system_dir, "\pMac OS ROM", &file) != noErr) {
        return false;
    }

    old = CurResFile();
    ref = FSpOpenResFile(&system, fsRdPerm);
    if (ref == -1) return false;
    vers = Get1Resource('vers', 1);
    ok = vers && GetHandleSize(vers) >= 2 && (*vers)[0] == 9 && (*vers)[1] == 0x22;
    CloseResFile(ref);
    UseResFile(old);
    return ok;
}

static Boolean find_mode2_target(short source_vref, Str255 out_hd_name)
{
    short boot = 0;
    long sys = 0;
    Boolean cd = false;
    Boolean companion = false;
    short hd_vol = 0;
    long hd_sys = 0;

    if (FindFolder(-32768, kSystemFolderType, false, &boot, &sys) != noErr ||
        source_vref == boot) {
        return false;
    }
    for (short i = 1; i < 128; i++) {
        Str255 name;
        HParamBlockRec pb;
        OSErr err;
        memset(&pb, 0, sizeof pb);
        pb.volumeParam.ioVolIndex = i;
        pb.volumeParam.ioNamePtr = name;
        err = PBHGetVInfoSync(&pb);
        if (err == nsvErr) {
            return cd && companion && hd_vol != 0 && valid_mode2_system(hd_vol, hd_sys);
        }
        if (err != noErr) return false;
        if (gt_is_ejected(&pb)) continue;
        {
            short vol = pb.volumeParam.ioVRefNum;
            Boolean locked = (pb.volumeParam.ioVAtrb & 0x8080) != 0;
            if (vol == boot) {
                cd = locked && EqualString(name, "\pMac OS 9.2.2", true, true);
            } else if (vol == source_vref) {
                companion = locked && EqualString(name, "\pSheepStation", true, true);
            } else if (!locked) {
                if (hd_vol != 0 || pb.volumeParam.ioVDrvInfo != 8) return false;
                hd_vol = vol;
                hd_sys = pb.volumeParam.ioVFndrInfo[0];
                memcpy(out_hd_name, name, (size_t)name[0] + 1);
            }
        }
    }
    return false;
}

static int run_mode2_on_locked_cd(short root_vref, long root_dir, Boolean machine_enhanced)
{
    Str255 hd_name;
    FSSpec installer_spec;
    FInfo finfo;

    if (!machine_enhanced) {
        gt_alert(kAlertStopAlert,
                 "\pSheepStation OS 9.3 requires an Enhanced Mac.",
                 "\pGuest Tools cannot be installed while started from a locked disc, and OS 9.3 "
                 "requires an Enhanced Mac. Use \"Clone & Upgrade to OS 9.3...\" in SheepStation instead.");
        return 0;
    }

    if (!find_mode2_target(root_vref, hd_name) ||
        FSMakeFSSpec(root_vref, root_dir, "\p:OS Upgrades:Install SheepStation OS", &installer_spec) != noErr ||
        FSpGetFInfo(&installer_spec, &finfo) != noErr ||
        finfo.fdType != 'APPL' || finfo.fdCreator != 'SS93') {
        gt_alert(kAlertStopAlert,
                 "\pStartup disk is read-only.",
                 "\pStart up from your Mac OS 9.2.2 hard disk to install Guest Tools, or finish "
                 "Mac OS Install on a single hard disk first to install SheepStation OS 9.3.");
        return 0;
    }

    {
        char hd_c[64];
        char msg_c[160];
        Str255 msg_p;
        gt_pstr_to_cstr(hd_name, hd_c, sizeof hd_c);
        snprintf(msg_c, sizeof msg_c, "Install SheepStation OS 9.3 on \"%s\"?", hd_c);
        gt_cstr_to_pstr(msg_c, msg_p);
        if (gt_confirm(msg_p,
                       "\pWhile started from the Mac OS 9.2.2 CD, Guest Tools for the running "
                       "system are skipped. Launch Install SheepStation OS to install OS 9.3 "
                       "and optionally pre-install Guest Tools onto your hard disk before restarting.",
                       "\pInstall OS 9.3...", "\pCancel")) {
            LaunchParamBlockRec lp;
            memset(&lp, 0, sizeof lp);
            lp.launchBlockID = extendedBlock;
            lp.launchEPBLength = extendedBlockLen;
            lp.launchControlFlags = launchContinue | launchNoFileFlags;
            lp.launchAppSpec = &installer_spec;
            if (LaunchApplication(&lp) != noErr) {
                gt_alert(kAlertStopAlert,
                         "\pCould not open Install SheepStation OS.",
                         "\pOpen the OS Upgrades folder on the SheepStation disc and double-click Install SheepStation OS.");
            }
        }
    }
    return 0;
}

int main(void)
{
    FSSpec idx_spec;
    char *idx_buf = NULL;
    size_t idx_len = 0;
    WizardManifest manifest = {0};
    ToolsReceipt prior_receipt;
    GtFolderLoc ext_disabled;
    char cur_display_sig[64];
    Boolean ati_disabled = false;
    Boolean stale_display_prefs = false;
    Boolean machine_enhanced = false;
    short root_vref = 0;
    long root_dir = 0;
    Boolean stopped_early = false;
    Boolean first_start = false;
    int i;

    gt_init_toolbox();
    RegisterAppearanceClient();
    AEEventHandlerUPP quit_handler = NewAEEventHandlerUPP(quit_setup);
    if (quit_handler)
        AEInstallEventHandler(kCoreEventClass, kAEQuitApplication, quit_handler, 0, false);
    AEEventHandlerUPP handler = NewAEEventHandlerUPP(note_restart);
    if (handler) {
        AEInstallEventHandler('NSGT', 'rReq', handler, 0, false);
        AEInstallEventHandler('NSGT', 'xIns', handler, kInstalled, false);
        AEInstallEventHandler('NSGT', 'xRem', handler, kRemoved, false);
        AEInstallEventHandler('NSGT', 'xCan', handler, kCanceled, false);
        AEInstallEventHandler('NSGT', 'xErr', handler, kChildError, false);
    }

    if (get_self_parent(&root_vref, &root_dir, &first_start) != noErr) {
        gt_alert(kAlertStopAlert,
                 "\pCould not locate the SheepStation disc.",
                 "\pRun SheepStation Setup from the SheepStation disc.");
        return 0;
    }

    machine_enhanced = gt_query_machine_enhanced();

    if (!gt_boot_volume_is_writable()) {
        return run_mode2_on_locked_cd(root_vref, root_dir, machine_enhanced);
    }

    if (gt_document_beside_me("\pGuest Tools Index", &idx_spec) != noErr) {
        gt_alert(kAlertStopAlert,
                 "\p\"Guest Tools Index\" was not found beside this program.",
                 "\pRun SheepStation Setup from the SheepStation disc.");
        return 0;
    }

    idx_buf = (char *)malloc(kMaxWizardIndexBytes + 2);
    if (idx_buf == NULL) {
        gt_alert(kAlertStopAlert,
                 "\pNot enough memory to read Guest Tools Index.",
                 "\pClose other applications and try again.");
        return 0;
    }

    if (gt_read_file_text(&idx_spec, idx_buf, kMaxWizardIndexBytes + 2, &idx_len) != noErr ||
        idx_len > kMaxWizardIndexBytes ||
        !parse_wizard_index(idx_buf, idx_len, &manifest)) {
        free(idx_buf);
        free_wizard_manifest(&manifest);
        gt_alert(kAlertStopAlert,
                 "\p\"Guest Tools Index\" is missing or unreadable.",
                 "\pEject SheepStation and choose Insert SheepStation Disc again in SheepStation.");
        return 0;
    }
    free(idx_buf);
    idx_buf = NULL;

    filter_manifest_for_capability(&manifest, machine_enhanced);
    if (manifest.count <= 0) {
        free_wizard_manifest(&manifest);
        gt_alert(kAlertStopAlert,
                 "\pNo eligible items found in Guest Tools Index.",
                 "\pCheck your Mac configuration in SheepStation and try again.");
        return 0;
    }

    read_tools_receipt(&prior_receipt);
    (void)find_extensions_disabled_folder(&ext_disabled);
    ati_disabled = ati_disabled_in_folder(&ext_disabled);
    compute_display_sig(cur_display_sig, sizeof cur_display_sig);
    if (prior_receipt.present &&
        prior_receipt.display_sig[0] != '\0' &&
        strcmp(prior_receipt.display_sig, cur_display_sig) != 0 &&
        display_preferences_exists()) {
        stale_display_prefs = true;
    }

    apply_applicability_hints(&manifest, first_start);

    if (tools_upgrade_status(&manifest, &prior_receipt) == kUpgradeAvailable) {
        char msg[128];
        Str255 msg_p;
        snprintf(msg, sizeof msg,
                 "Guest Tools update available (v%ld -> v%ld).",
                 prior_receipt.disc_version, manifest.disc_version);
        gt_cstr_to_pstr(msg, msg_p);
        gt_alert(kAlertNoteAlert, msg_p,
                 "\pSelect the tools you want to update in Setup Guest Tools.");
    }

    if (stale_display_prefs) {
        gt_alert(kAlertNoteAlert,
                 "\pDisplay Preferences may be outdated.",
                 "\pDisplay resolution or monitor count changed since the previous Guest Tools setup. "
                 "If colors or monitor positions look misplaced, check Monitors or remove "
                 "System Folder:Preferences:Display Preferences.");
    }

    if (ati_disabled) {
        gt_alert(kAlertNoteAlert,
                 "\pATI Graphics Accelerator is currently disabled.",
                 "\pIt was found in your disabled extensions folder. Enable it in Extensions Manager "
                 "if you want hardware 3D acceleration.");
    }

    if (!run_setup(&manifest, false, false, false)) {
        free_wizard_manifest(&manifest);
        return 0;
    }

    for (i = 0; i < manifest.count; i++) {
        manifest.items[i].outcome = manifest.items[i].checked ? kOutcomePending : kOutcomeNotSelected;
    }

    for (i = 0; i < manifest.count; i++) {
        WizardItem *item = &manifest.items[i];
        ProcessSerialNumber child_psn;
        Boolean is_appl = false;
        OSErr err;

        if (!item->checked) continue;

        if (strcmp(item->id, "hibernate") == 0 &&
            file_in_folder(&ext_disabled, "\pSheepStation Hibernate") &&
            !confirm_disabled_extension_override("SheepStation Hibernate")) {
            item->outcome = kOutcomeSkipped;
            continue;
        }
        if (strcmp(item->id, "webcam") == 0 &&
            file_in_folder(&ext_disabled, "\pSheepStation Webcam") &&
            !confirm_disabled_extension_override("SheepStation Webcam")) {
            item->outcome = kOutcomeSkipped;
            continue;
        }
        if (strcmp(item->id, "pointer") == 0 &&
            file_in_folder(&ext_disabled, "\pSheepStation Pointer") &&
            !confirm_disabled_extension_override("SheepStation Pointer")) {
            item->outcome = kOutcomeSkipped;
            continue;
        }

        err = launch_component_entry(root_vref, root_dir, item, &child_psn, &is_appl);
        if (err != noErr) {
            item->outcome = kOutcomeFailed;
            continue;
        }

        if (item->mode == kModeRun) {
            if (is_appl) {
                WaitResult wr = wait_for_child(child_psn, item->name);
                awaiting = false;
                if (wr == kWaitFinished) {
                    item->outcome = reported;
                    bring_self_to_front();
                } else {
                    item->outcome = reported == kOutcomeRan ? kOutcomeSkipped : reported;
                    if (wr != kWaitSkipped) {
                        stopped_early = true;
                        break;
                    }
                }
            } else {
                gt_yield_ticks(30);
                item->outcome = kOutcomeRan;
            }
        } else {
            SInt16 choice;
            gt_yield_ticks(45);
            choice = prompt_interactive_step(item->name);
            if (choice == kAlertStdAlertOKButton) {
                item->outcome = kOutcomeRan;
            } else if (choice == kAlertStdAlertOtherButton) {
                item->outcome = kOutcomeSkipped;
            } else {
                item->outcome = kOutcomeSkipped;
                stopped_early = true;
                break;
            }
        }
    }

    if (stopped_early) {
        for (i = 0; i < manifest.count; i++) {
            if (manifest.items[i].outcome == kOutcomePending) {
                manifest.items[i].outcome = kOutcomeSkipped;
            }
        }
    }

    {
        /* Atomic commit order: only publish the versioned receipt LAST after
         * selected steps complete without failure and FlushVol succeeds.
         * Also emit the host installation receipt only when receipt write
         * succeeds and at least one component reported kInstalled. */
        Boolean installed_any = false;
        Boolean ran_any = false;
        Boolean had_failure = false;
        ToolsCommitOps ops;
        for (i = 0; i < manifest.count; i++) {
            if (manifest.items[i].outcome == kInstalled) installed_any = true;
            if (manifest.items[i].outcome == kOutcomeRan ||
                manifest.items[i].outcome == kInstalled) {
                ran_any = true;
            }
            if (manifest.items[i].outcome == kOutcomeFailed ||
                manifest.items[i].outcome == kChildError) {
                had_failure = true;
            }
        }
        ops.publish_fn = publish_tools_receipt_atomic;
        ops.emit_fn = gt_emit_guest_tools_installed;
        ops.alert_fn = alert_receipt_error;
        (void)commit_tools_receipt_and_notify(&manifest, cur_display_sig,
                                              ran_any, installed_any,
                                              had_failure, stopped_early, &ops);
    }

    bring_self_to_front();
    if (run_setup(&manifest, true, stopped_early, restart_pending)) request_finder_restart();
    free_wizard_manifest(&manifest);
    return 0;
}
#endif /* !SETUP_GUEST_TOOLS_HOST_TEST */
