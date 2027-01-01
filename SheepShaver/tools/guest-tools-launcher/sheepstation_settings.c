/*
 * "SheepStation Settings": Period-authentic PowerPC Mac OS 9 Control Panel
 * application for SheepStation (Issue #35).
 *
 * - Native Appearance Manager Platinum UI with 3 tabs (General, Hardware,
 *   Sharing & Network), etched group boxes, inline Mac Name TextEdit field
 *   with Platinum focus ring, live Quick Toggles, and a 4-step Platinum
 *   Mac Memory slider (64 / 128 / 256 / 512 MB, staged for next restart).
 * - Communicates with SheepStation via OP_DEBUG_STR (0xfe67) register returns
 *   (zero guest RAM writes; works with Networking Off, VDE, or NAT).
 * - Optional, reversible, self-contained copy into Control Panels or Apple
 *   Menu Items (copies data+resource forks + Finder info, never an alias;
 *   zero INITs or System Extensions).
 */
#include "guest_tools_common.h"

#include <Processes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

/* AppearanceLib exports omitted by Retro68's Multiverse.h. */
extern pascal SInt32 RegisterAppearanceClient(void);
extern pascal SInt32 CreateRootControl(WindowPtr window, ControlHandle *root);
extern pascal SInt32 SetThemeWindowBackground(WindowPtr window, UInt16 brush, Boolean redraw);
extern pascal OSErr SetControlData(ControlHandle inControl, SInt16 inPart,
                                   ResType inTagName, Size inSize, const void *inData);
extern pascal OSErr ActivateControl(ControlHandle inControl);
extern pascal OSErr DeactivateControl(ControlHandle inControl);
extern pascal SInt32 UseThemeFont(UInt16 font, ScriptCode script);
extern pascal SInt32 DrawThemeTabPane(const Rect *inRect, UInt32 inState);
extern pascal SInt32 DrawThemeTab(const Rect *inRect, UInt16 inStyle, UInt16 inDirection,
                                  void *labelProc, UInt32 userData);
extern pascal SInt32 DrawThemePrimaryGroup(const Rect *inRect, UInt32 inState);
extern pascal SInt32 DrawThemeEditTextFrame(const Rect *inRect, UInt32 inState);
extern pascal SInt32 DrawThemeFocusRect(const Rect *inRect, Boolean inHasFocus);

enum {
    kWinWidth = 564,
    kWinHeight = 396,
    kPollIntervalTicks = 30,

    /* Appearance Manager constants */
    kThemeBrushDialogBackgroundActive = 1,
    kThemeBrushDialogBackgroundInactive = 2,
    kThemeSystemFont = 0,
    kThemeSmallSystemFont = 1,
    kThemeStateInactive = 0,
    kThemeStateActive = 1,
    kThemeTabNonFront = 0,
    kThemeTabNonFrontPressed = 1,
    kThemeTabNonFrontInactive = 2,
    kThemeTabFront = 3,
    kThemeTabFrontInactive = 4,
    kThemeTabNorth = 0,
    kControlEntireControl = 0,
    kControlPushButtonDefaultTag = 'dflt',
    /* kControlSliderProc (48) | kControlSliderLiveFeedback (1) | kControlSliderHasTickMarks (2) */
    kControlSliderLiveTicksProc = 51,

    kOnSystemDisk = -32768,
    kDontCreateFolder = false,
    kHasBeenInited = 0x0100,
    osMask = 1 << osEvt,
    kSuspendResumeMessage = 0x01,
    kResumeFlag = 0x01,

    kTabGeneral = 0,
    kTabHardware = 1,
    kTabSharing = 2,
    kTabCount = 3,

    /* Wire protocol constants matching guest_settings_bridge.h */
    kGsHeader = 0x53010000u,
    kGsNameHeader = 0x53020000u,
    kGsNameMaxLen = 63,
    kGsNameMaxChunks = 6,

    kFlagHostConnected       = 1u << 0,
    kFlagSheepSslEffective   = 1u << 1,
    kFlagPrinterEffective    = 1u << 2,
    kFlagGhostscriptAvail    = 1u << 3,
    kFlagPrinterOpenPreview  = 1u << 4,
    kFlagSharedFolderConfig  = 1u << 5,
    kFlagDynamicResize       = 1u << 6,
    kFlagResolutionLocked    = 1u << 7,
    kFlagClipboardEnabled    = 1u << 8,
    kFlagHostAudioMuted      = 1u << 9,
    kFlagMouseGrabbed        = 1u << 10,
    kFlagFullscreen          = 1u << 11,
    kFlagCanToggleResLock    = 1u << 12,
    kFlagCanTogglePreview    = 1u << 13,
    kFlagCanToggleAudioMute  = 1u << 14,
    kFlagCanOpenSettings     = 1u << 15,

    kResRejected = 0u,
    kResAccepted = 1u,
    kResRateLimited = 2u,

    /* Mixed Mode ProcInfo: kCStackBased | 4B D0 result | 4B pstr | 4B out_regs */
    kGuestSettingsProcInfo =
        kCStackBased
        | (kFourByteCode << 4)
        | (kFourByteCode << 6)
        | (kFourByteCode << 8)
};

_Static_assert(TARGET_CPU_PPC && sizeof(void *) == 4 && sizeof(UInt32) == 4,
               "Mixed Mode 68k stub requires PPC32 CFM");
_Static_assert(kGuestSettingsProcInfo == 0x000003f1,
               "kCStackBased | 4B D0 result | 4B arg1 | 4B arg2");

static const UInt32 kRamStepsMb[4] = { 64u, 128u, 256u, 512u };
static const char *const kTabTitles[kTabCount] = { "General", "Hardware", "Sharing & Network" };

/* Reuses M68K_EMUL_OP_DEBUG_STR (0xfe67) with zero guest RAM writes from the
 * engine: the engine fills 68k registers d0..d3 and this guest 68k stub writes
 * them into out_regs[0..3] while preserving callee-saved d2/d3. */
static UInt16 kGuestSettingsStub[] = {
    0x2f02,         /* move.l d2,-(sp) */
    0x2f03,         /* move.l d3,-(sp) */
    0x2f2f, 0x000c, /* move.l 12(sp),-(sp)  -> pstr */
    0x42a7,         /* clr.l  -(sp)         -> dummy return slot */
    0x7000,         /* moveq  #0,d0 */
    0x7200,         /* moveq  #0,d1 */
    0x7400,         /* moveq  #0,d2 */
    0x7600,         /* moveq  #0,d3 */
    0xfe67,         /* M68K_EMUL_OP_DEBUG_STR */
    0x508f,         /* addq.l #8,sp */
    0x226f, 0x0010, /* movea.l 16(sp),a1    -> out_regs */
    0x22c0,         /* move.l d0,(a1)+ */
    0x22c1,         /* move.l d1,(a1)+ */
    0x22c2,         /* move.l d2,(a1)+ */
    0x22c3,         /* move.l d3,(a1)+ */
    0x261f,         /* move.l (sp)+,d3 */
    0x241f,         /* move.l (sp)+,d2 */
    0x4e75          /* rts */
};

static UInt32 invoke_bridge(const char *msg, UInt32 out_regs[4])
{
    static Boolean cache_synced = false;
    Str255 pstr;
    out_regs[0] = out_regs[1] = out_regs[2] = out_regs[3] = 0;
    if (!gt_host_present()) {
        return 0u;
    }
    gt_cstr_to_pstr(msg, pstr);
    if (!cache_synced) {
        MakeDataExecutable(kGuestSettingsStub, sizeof kGuestSettingsStub);
        cache_synced = true;
    }
    return (UInt32)CallUniversalProc((UniversalProcPtr)(void *)kGuestSettingsStub,
                                     kGuestSettingsProcInfo, pstr, out_regs);
}

typedef struct {
    Boolean supported;
    UInt32 d0;
    UInt32 d1;
    UInt32 gen;
    UInt32 d3;
} GuestStatus;

static void fetch_status(GuestStatus *st)
{
    UInt32 regs[4];
    invoke_bridge("[SHEEPSTATION-SETTINGS]status", regs);
    st->supported = ((regs[0] & 0xffff0000u) == kGsHeader);
    st->d0 = st->supported ? regs[0] : 0u;
    st->d1 = st->supported ? regs[1] : 0u;
    st->gen = st->supported ? regs[2] : 0u;
    st->d3 = st->supported ? regs[3] : 0u;
}

static void fetch_vm_name_consistent(char *out, size_t cap, UInt32 *out_name_gen)
{
    int attempt;
    if (!out || cap == 0) return;
    out[0] = '\0';
    for (attempt = 0; attempt < 3; ++attempt) {
        GuestStatus before, after;
        size_t pos = 0;
        unsigned chunk;
        fetch_status(&before);
        if (!before.supported) break;
        for (chunk = 0; chunk < kGsNameMaxChunks; ++chunk) {
            char cmd[48];
            UInt32 regs[4];
            UInt32 total_len, chunk_len, i;
            snprintf(cmd, sizeof cmd, "[SHEEPSTATION-SETTINGS]name:%u", chunk);
            invoke_bridge(cmd, regs);
            if ((regs[0] & 0xffff0000u) != kGsNameHeader)
                break;
            total_len = (regs[0] >> 8) & 0xffu;
            chunk_len = regs[0] & 0xffu;
            if (chunk_len > 12u) chunk_len = 12u;
            for (i = 0; i < chunk_len && pos + 1 < cap; ++i) {
                UInt32 word = regs[1u + (i / 4u)];
                unsigned shift = 24u - 8u * (i % 4u);
                out[pos++] = (char)((word >> shift) & 0xffu);
            }
            if (pos >= total_len || chunk_len == 0u)
                break;
        }
        out[pos] = '\0';
        fetch_status(&after);
        if (out_name_gen) *out_name_gen = (after.d3 >> 24) & 0xffu;
        if (((before.d3 >> 24) & 0xffu) == ((after.d3 >> 24) & 0xffu))
            return;
    }
}

static UInt32 request_open_section(const char *section)
{
    char cmd[96];
    UInt32 regs[4];
    snprintf(cmd, sizeof cmd, "[SHEEPSTATION-SETTINGS]open:%s", section);
    return invoke_bridge(cmd, regs);
}

static UInt32 request_set_toggle(const char *key, Boolean val)
{
    char cmd[96];
    UInt32 regs[4];
    snprintf(cmd, sizeof cmd, "[SHEEPSTATION-SETTINGS]toggle:%s:%d", key, val ? 1 : 0);
    return invoke_bridge(cmd, regs);
}

static UInt32 request_set_vm_name(const char *name)
{
    char cmd[128];
    UInt32 regs[4];
    snprintf(cmd, sizeof cmd, "[SHEEPSTATION-SETTINGS]rename:%s", name ? name : "");
    return invoke_bridge(cmd, regs);
}

static UInt32 request_set_ram_mb(UInt32 mb)
{
    char cmd[64];
    UInt32 regs[4];
    snprintf(cmd, sizeof cmd, "[SHEEPSTATION-SETTINGS]ram:%lu", (unsigned long)mb);
    return invoke_bridge(cmd, regs);
}

static ConstStr255Param const kInstalledAppName = "\pSheepStation Settings";

static Boolean get_self_spec(FSSpec *out)
{
    ProcessSerialNumber psn = {0, kCurrentProcess};
    ProcessInfoRec info;
    memset(&info, 0, sizeof info);
    info.processInfoLength = sizeof info;
    info.processAppSpec = out;
    return GetProcessInformation(&psn, &info) == noErr;
}

static Boolean check_installed_in(OSType folder_type, FSSpec *out_spec, Boolean *is_self)
{
    short vref = 0;
    long dir_id = 0;
    FSSpec spec;
    FSSpec self_spec;

    if (is_self) *is_self = false;
    if (FindFolder(kOnSystemDisk, folder_type, kDontCreateFolder, &vref, &dir_id) != noErr)
        return false;
    if (FSMakeFSSpec(vref, dir_id, kInstalledAppName, &spec) != noErr)
        return false;
    if (out_spec) *out_spec = spec;
    if (is_self && get_self_spec(&self_spec)) {
        *is_self = (self_spec.vRefNum == spec.vRefNum &&
                    self_spec.parID == spec.parID &&
                    self_spec.name[0] == spec.name[0] &&
                    memcmp(self_spec.name + 1, spec.name + 1, spec.name[0]) == 0);
    }
    return true;
}

static OSErr copy_fork(FSSpec *src, FSSpec *dst, Boolean resource)
{
    short in_ref = 0, out_ref = 0;
    long rem = 0;
    static char buf[16384];
    OSErr err = resource ? FSpOpenRF(src, fsRdPerm, &in_ref) : FSpOpenDF(src, fsRdPerm, &in_ref);
    if (err != noErr) return err;
    err = GetEOF(in_ref, &rem);
    if (err != noErr || rem == 0) {
        FSClose(in_ref);
        return err;
    }
    err = resource ? FSpOpenRF(dst, fsWrPerm, &out_ref) : FSpOpenDF(dst, fsWrPerm, &out_ref);
    if (err != noErr) {
        FSClose(in_ref);
        return err;
    }
    while (err == noErr && rem > 0) {
        long chunk = rem < (long)sizeof(buf) ? rem : (long)sizeof(buf);
        long actual = chunk;
        err = FSRead(in_ref, &actual, buf);
        if (err == noErr && actual != chunk) err = eofErr;
        if (err == noErr) {
            err = FSWrite(out_ref, &actual, buf);
            if (err == noErr && actual != chunk) err = ioErr;
        }
        rem -= chunk;
    }
    {
        OSErr close_out = FSClose(out_ref);
        OSErr close_in = FSClose(in_ref);
        if (err != noErr) return err;
        if (close_out != noErr) return close_out;
        return close_in;
    }
}

static OSErr copy_self_to_folder(OSType folder_type)
{
    FSSpec self_spec, dst_spec, tmp_spec;
    CInfoPBRec src_info, dst_info;
    short vref = 0;
    long dir_id = 0;
    OSErr err;

    if (!gt_boot_volume_is_writable()) return -44; /* wPrErr */
    if (!get_self_spec(&self_spec)) return fnfErr;
    err = FindFolder(kOnSystemDisk, folder_type, kDontCreateFolder, &vref, &dir_id);
    if (err != noErr) return err;

    err = FSMakeFSSpec(vref, dir_id, "\pSheepStation Settings.tmp", &tmp_spec);
    if (err == noErr) FSpDelete(&tmp_spec);
    else if (err != fnfErr) return err;

    memset(&src_info, 0, sizeof src_info);
    src_info.hFileInfo.ioVRefNum = self_spec.vRefNum;
    src_info.hFileInfo.ioDirID = self_spec.parID;
    src_info.hFileInfo.ioNamePtr = self_spec.name;
    err = PBGetCatInfoSync(&src_info);
    if (err != noErr) return err;

    err = FSpCreate(&tmp_spec, src_info.hFileInfo.ioFlFndrInfo.fdCreator,
                    src_info.hFileInfo.ioFlFndrInfo.fdType, smSystemScript);
    if (err != noErr) return err;

    if (src_info.hFileInfo.ioFlLgLen != 0)
        err = copy_fork(&self_spec, &tmp_spec, false);
    if (err == noErr && src_info.hFileInfo.ioFlRLgLen != 0)
        err = copy_fork(&self_spec, &tmp_spec, true);
    if (err != noErr) {
        FSpDelete(&tmp_spec);
        return err;
    }

    memset(&dst_info, 0, sizeof dst_info);
    dst_info.hFileInfo.ioVRefNum = tmp_spec.vRefNum;
    dst_info.hFileInfo.ioDirID = tmp_spec.parID;
    dst_info.hFileInfo.ioNamePtr = tmp_spec.name;
    if (PBGetCatInfoSync(&dst_info) == noErr) {
        dst_info.hFileInfo.ioFlFndrInfo = src_info.hFileInfo.ioFlFndrInfo;
        dst_info.hFileInfo.ioFlFndrInfo.fdFlags &= (short)~kHasBeenInited;
        dst_info.hFileInfo.ioFlFndrInfo.fdLocation.h = 0;
        dst_info.hFileInfo.ioFlFndrInfo.fdLocation.v = 0;
        dst_info.hFileInfo.ioDirID = tmp_spec.parID;
        PBSetCatInfoSync(&dst_info);
    }

    err = FSMakeFSSpec(vref, dir_id, kInstalledAppName, &dst_spec);
    if (err == noErr) {
        if (self_spec.vRefNum == dst_spec.vRefNum &&
            self_spec.parID == dst_spec.parID &&
            self_spec.name[0] == dst_spec.name[0] &&
            memcmp(self_spec.name + 1, dst_spec.name + 1, self_spec.name[0]) == 0) {
            FSpDelete(&tmp_spec);
            return noErr;
        }
        err = FSpDelete(&dst_spec);
        if (err != noErr) {
            FSpDelete(&tmp_spec);
            return err;
        }
    } else if (err != fnfErr) {
        FSpDelete(&tmp_spec);
        return err;
    }

    err = FSpRename(&tmp_spec, kInstalledAppName);
    if (err != noErr)
        FSpDelete(&tmp_spec);
    return err;
}

typedef struct {
    WindowPtr window;
    ControlHandle root;
    Boolean active;
    Boolean done;
    int current_tab;
    Rect tab_rects[kTabCount];
    Rect pane_rect;

    /* Tab 0: General */
    Rect name_frame_rect;
    TEHandle name_te;
    Boolean name_focused;
    Boolean name_dirty;
    char host_vm_name[kGsNameMaxLen + 1];
    UInt32 last_name_gen;
    ControlHandle btn_apply_name;
    ControlHandle cb_audio;
    ControlHandle cb_reslock;
    ControlHandle cb_preview;

    /* Tab 1: Hardware */
    ControlHandle slider_ram;
    ControlHandle btn_memory;
    ControlHandle btn_display;
    ControlHandle btn_input;
    ControlHandle btn_sound;

    /* Tab 2: Sharing & Network */
    ControlHandle btn_network;
    ControlHandle btn_shared;
    ControlHandle btn_general;

    /* Persistent bottom bar */
    ControlHandle btn_install;
    ControlHandle btn_refresh;
    ControlHandle btn_close;

    GuestStatus status;
    unsigned long next_poll;
    Boolean pending_reconcile;
    Boolean installed_any;
    Boolean installed_cp;
    Boolean installed_am;
    char banner[128];
} SettingsUI;

static int ram_mb_to_slider_index(UInt32 mb)
{
    if (mb <= 64u) return 0;
    if (mb <= 128u) return 1;
    if (mb <= 256u) return 2;
    return 3;
}

static Boolean ram_index_allowed(UInt32 mask, int idx)
{
    if (idx < 0 || idx > 3) return false;
    return (mask & (1u << idx)) != 0u;
}

static int count_bits4(UInt32 mask)
{
    int c = 0, i;
    for (i = 0; i < 4; ++i)
        if (mask & (1u << i)) ++c;
    return c;
}

static void refresh_install_state(SettingsUI *ui)
{
    ui->installed_cp = check_installed_in('ctrl', NULL, NULL);
    ui->installed_am = check_installed_in('amnu', NULL, NULL);
    ui->installed_any = ui->installed_cp || ui->installed_am;
    if (ui->btn_install) {
        SetControlTitle(ui->btn_install,
                        ui->installed_any ? "\pRemove Install..." : "\pInstall on Mac...");
    }
}

static void set_control_enabled(ControlHandle ctl, Boolean enabled)
{
    if (!ctl) return;
    if (enabled) ActivateControl(ctl);
    else DeactivateControl(ctl);
}

static void set_control_visible(ControlHandle ctl, Boolean visible)
{
    if (!ctl) return;
    if (visible) ShowControl(ctl);
    else HideControl(ctl);
}

static void get_te_text_cstr(TEHandle te, char *out, size_t cap)
{
    size_t len;
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!te) return;
    len = (size_t)((*te)->teLength);
    if (len >= cap) len = cap - 1;
    if (len > 0) {
        HLock((*te)->hText);
        memcpy(out, *(*te)->hText, len);
        HUnlock((*te)->hText);
    }
    out[len] = '\0';
}

static void begin_te_port(SettingsUI *ui)
{
    RGBColor black = { 0x0000, 0x0000, 0x0000 };
    RGBColor white = { 0xffff, 0xffff, 0xffff };
    if (!ui || !ui->window) return;
    SetPort(ui->window);
    RGBForeColor(&black);
    RGBBackColor(&white);
}

static void end_te_port(SettingsUI *ui)
{
    if (!ui || !ui->window) return;
    SetPort(ui->window);
    SetThemeWindowBackground(
        ui->window,
        ui->active ? kThemeBrushDialogBackgroundActive : kThemeBrushDialogBackgroundInactive,
        false);
}

static void set_te_text_cstr(SettingsUI *ui, const char *cstr)
{
    char buf[kGsNameMaxLen + 1];
    size_t len;
    if (!ui || !ui->name_te) return;
    len = cstr ? strlen(cstr) : 0;
    if (len > kGsNameMaxLen) len = kGsNameMaxLen;
    if (len > 0) memcpy(buf, cstr, len);
    buf[len] = '\0';
    begin_te_port(ui);
    TESetText(buf, (long)len, ui->name_te);
    TESetSelect((long)len, (long)len, ui->name_te);
    end_te_port(ui);
}

static void trim_name_copy(const char *src, char *dst, size_t cap)
{
    size_t len = src ? strlen(src) : 0;
    size_t s = 0, e = len, n;
    while (s < e && ((unsigned char)src[s] == ' ' || (unsigned char)src[s] == 0xcau)) ++s;
    while (e > s && ((unsigned char)src[e - 1] == ' ' || (unsigned char)src[e - 1] == 0xcau)) --e;
    n = e - s;
    if (n >= cap) n = cap - 1;
    if (n > 0) memcpy(dst, src + s, n);
    dst[n] = '\0';
}

static void update_apply_button_state(SettingsUI *ui)
{
    Boolean connected = ui->status.supported && ((ui->status.d0 & kFlagHostConnected) != 0);
    char cur[kGsNameMaxLen + 1];
    char trimmed[kGsNameMaxLen + 1];
    Boolean can_apply = false;
    get_te_text_cstr(ui->name_te, cur, sizeof cur);
    trim_name_copy(cur, trimmed, sizeof trimmed);
    ui->name_dirty = (strcmp(cur, ui->host_vm_name) != 0);
    if (connected && trimmed[0] != '\0' && strcmp(trimmed, ui->host_vm_name) != 0)
        can_apply = true;
    set_control_enabled(ui->btn_apply_name, ui->active && can_apply);
}

static void set_name_focus(SettingsUI *ui, Boolean want_focus)
{
    Boolean allow = want_focus && ui->active && ui->current_tab == kTabGeneral &&
                    ui->status.supported && ((ui->status.d0 & kFlagHostConnected) != 0);
    if (ui->name_focused == allow)
        return;
    ui->name_focused = allow;
    if (ui->name_te && ui->window) {
        begin_te_port(ui);
        if (allow) TEActivate(ui->name_te);
        else TEDeactivate(ui->name_te);
        end_te_port(ui);
    }
    if (ui->window) {
        Rect r = ui->name_frame_rect;
        InsetRect(&r, -4, -4);
        SetPort(ui->window);
        InvalRect(&r);
    }
}

static void apply_tab_visibility(SettingsUI *ui)
{
    Boolean g = (ui->current_tab == kTabGeneral);
    Boolean h = (ui->current_tab == kTabHardware);
    Boolean s = (ui->current_tab == kTabSharing);

    if (!g) set_name_focus(ui, false);

    set_control_visible(ui->btn_apply_name, g);
    set_control_visible(ui->cb_audio, g);
    set_control_visible(ui->cb_reslock, g);
    set_control_visible(ui->cb_preview, g);

    set_control_visible(ui->slider_ram, h);
    set_control_visible(ui->btn_memory, h);
    set_control_visible(ui->btn_display, h);
    set_control_visible(ui->btn_input, h);
    set_control_visible(ui->btn_sound, h);

    set_control_visible(ui->btn_network, s);
    set_control_visible(ui->btn_shared, s);
    set_control_visible(ui->btn_general, s);
}

static void sync_controls_ex(SettingsUI *ui, Boolean force_name_sync)
{
    Boolean connected = ui->status.supported && ((ui->status.d0 & kFlagHostConnected) != 0);
    Boolean can_open = connected && ((ui->status.d0 & kFlagCanOpenSettings) != 0);
    UInt32 ram_mask = ui->status.supported ? ((ui->status.d3 >> 16) & 0x0fu) : 0u;
    UInt32 cfg_ram = ui->status.supported ? ((ui->status.d1 >> 16) & 0xffffu) : 256u;
    UInt32 name_gen = ui->status.supported ? ((ui->status.d3 >> 24) & 0xffu) : 0u;
    Boolean can_slide_ram = connected && (count_bits4(ram_mask) > 1);

    if (ui->status.supported &&
        (force_name_sync || name_gen != ui->last_name_gen || ui->host_vm_name[0] == '\0')) {
        char latest[kGsNameMaxLen + 1];
        UInt32 confirmed_gen = name_gen;
        fetch_vm_name_consistent(latest, sizeof latest, &confirmed_gen);
        ui->last_name_gen = confirmed_gen;
        if (force_name_sync || strcmp(latest, ui->host_vm_name) != 0) {
            strncpy(ui->host_vm_name, latest, sizeof(ui->host_vm_name) - 1);
            ui->host_vm_name[sizeof(ui->host_vm_name) - 1] = '\0';
            if (force_name_sync || !ui->name_dirty) {
                set_te_text_cstr(ui, ui->host_vm_name);
                ui->name_dirty = false;
            }
        }
    }

    if (ui->cb_audio) {
        SetControlValue(ui->cb_audio, (ui->status.d0 & kFlagHostAudioMuted) ? 1 : 0);
        set_control_enabled(ui->cb_audio, ui->active && connected && ((ui->status.d0 & kFlagCanToggleAudioMute) != 0));
    }
    if (ui->cb_reslock) {
        SetControlValue(ui->cb_reslock, (ui->status.d0 & kFlagResolutionLocked) ? 1 : 0);
        set_control_enabled(ui->cb_reslock, ui->active && connected && ((ui->status.d0 & kFlagCanToggleResLock) != 0));
    }
    if (ui->cb_preview) {
        SetControlValue(ui->cb_preview, (ui->status.d0 & kFlagPrinterOpenPreview) ? 1 : 0);
        set_control_enabled(ui->cb_preview, ui->active && connected && ((ui->status.d0 & kFlagCanTogglePreview) != 0));
    }
    if (ui->slider_ram) {
        SetControlValue(ui->slider_ram, (short)ram_mb_to_slider_index(cfg_ram ? cfg_ram : 256u));
        set_control_enabled(ui->slider_ram, ui->active && can_slide_ram);
    }

    set_control_enabled(ui->btn_memory, ui->active && can_open);
    set_control_enabled(ui->btn_display, ui->active && can_open);
    set_control_enabled(ui->btn_input, ui->active && can_open);
    set_control_enabled(ui->btn_sound, ui->active && can_open);
    set_control_enabled(ui->btn_network, ui->active && can_open);
    set_control_enabled(ui->btn_shared, ui->active && can_open);
    set_control_enabled(ui->btn_general, ui->active && can_open);
    set_control_enabled(ui->btn_install, ui->active);
    set_control_enabled(ui->btn_refresh, ui->active);
    set_control_enabled(ui->btn_close, ui->active);
    update_apply_button_state(ui);
    refresh_install_state(ui);
}

static void sync_controls(SettingsUI *ui)
{
    sync_controls_ex(ui, false);
}

static void draw_cstr(short x, short y, const char *text)
{
    Str255 pstr;
    gt_cstr_to_pstr(text ? text : "", pstr);
    MoveTo(x, y);
    DrawString(pstr);
}

static void draw_cstr_clipped(short x, short y, short max_x, const char *text)
{
    RgnHandle saved = NewRgn();
    Rect clip;
    if (saved) GetClip(saved);
    SetRect(&clip, x, (short)(y - 14), max_x, (short)(y + 6));
    ClipRect(&clip);
    draw_cstr(x, y, text);
    if (saved) {
        SetClip(saved);
        DisposeRgn(saved);
    }
}

static void draw_group_box(const Rect *r, const char *title, Boolean active)
{
    Str255 pstr;
    short tw;
    Rect title_bg;
    /* Interior of Platinum DrawThemeTabPane is #EEEEEE (0xEEEE), distinct from #DDDDDD dialog background. */
    RGBColor pane_bg = { 0xeeee, 0xeeee, 0xeeee };
    RGBColor fg_active = { 0x0000, 0x0000, 0x0000 };
    RGBColor fg_inactive = { 0x6666, 0x6666, 0x6666 };

    DrawThemePrimaryGroup(r, active ? kThemeStateActive : kThemeStateInactive);

    UseThemeFont(kThemeSmallSystemFont, smSystemScript);
    TextFace(bold);
    gt_cstr_to_pstr(title, pstr);
    tw = StringWidth(pstr);
    SetRect(&title_bg, (short)(r->left + 10), (short)(r->top - 6),
            (short)(r->left + 18 + tw), (short)(r->top + 7));
    RGBBackColor(&pane_bg);
    EraseRect(&title_bg);
    RGBForeColor(active ? &fg_active : &fg_inactive);
    MoveTo((short)(r->left + 14), (short)(r->top + 4));
    DrawString(pstr);
    TextFace(normal);
}

static void draw_status_row(short label_x, short value_x, short max_x, short y,
                            const char *label, const char *value, Boolean active)
{
    RGBColor fg_active = { 0x0000, 0x0000, 0x0000 };
    RGBColor fg_muted = { 0x3333, 0x3333, 0x3333 };
    RGBColor fg_inactive = { 0x6666, 0x6666, 0x6666 };

    UseThemeFont(kThemeSmallSystemFont, smSystemScript);
    TextFace(bold);
    RGBForeColor(active ? &fg_active : &fg_inactive);
    draw_cstr(label_x, y, label);
    TextFace(normal);
    RGBForeColor(active ? &fg_muted : &fg_inactive);
    draw_cstr_clipped(value_x, y, max_x, value);
}

static void draw_window(SettingsUI *ui)
{
    Rect r;
    RGBColor black = { 0x0000, 0x0000, 0x0000 };
    RGBColor muted = { 0x4444, 0x4444, 0x4444 };
    RGBColor dim = { 0x7777, 0x7777, 0x7777 };
    RGBColor white = { 0xffff, 0xffff, 0xffff };
    RGBColor pane_bg = { 0xeeee, 0xeeee, 0xeeee };
    int i;
    Boolean supported = ui->status.supported;
    Boolean connected = supported && ((ui->status.d0 & kFlagHostConnected) != 0);
    UInt32 d0 = ui->status.d0;
    UInt32 d1 = ui->status.d1;
    UInt32 d3 = ui->status.d3;
    UInt32 net_mode = d1 & 0x3u;
    UInt32 vm_mode = (d1 >> 2) & 0x3u;
    UInt32 scale5 = (d1 >> 8) & 0xffu;
    UInt32 scale_pct = scale5 ? (scale5 * 5u) : 150u;
    UInt32 cfg_ram = (d1 >> 16) & 0xffffu;
    UInt32 run_ram = d3 & 0xffffu;
    UInt32 ram_mask = (d3 >> 16) & 0x0fu;
    const char *banner_text = ui->banner;
    char buf[128];

    if (cfg_ram == 0u) cfg_ram = 256u;
    if (run_ram == 0u) run_ram = cfg_ram;

    SetPort(ui->window);
    SetThemeWindowBackground(
        ui->window,
        ui->active ? kThemeBrushDialogBackgroundActive : kThemeBrushDialogBackgroundInactive,
        false);
    r = ui->window->portRect;
    EraseRect(&r);

    /* Header title + live banner */
    UseThemeFont(kThemeSystemFont, smSystemScript);
    TextFace(bold);
    RGBForeColor(ui->active ? &black : &dim);
    draw_cstr(16, 22, "SheepStation Settings");

    UseThemeFont(kThemeSmallSystemFont, smSystemScript);
    TextFace(normal);
    RGBForeColor(ui->active ? &muted : &dim);
    if (!banner_text[0]) {
        if (!supported)
            banner_text = "Host bridge unavailable (requires current SheepStation build).";
        else if (connected)
            banner_text = "Connected to SheepStation on your Mac. Changes stay in sync.";
        else
            banner_text = "Standalone mode: launch from SheepStation for live controls.";
    }
    draw_cstr_clipped(16, 39, (short)(kWinWidth - 16), banner_text);

    /* Appearance Manager Tab Pane + Tabs */
    DrawThemeTabPane(&ui->pane_rect, ui->active ? kThemeStateActive : kThemeStateInactive);
    for (i = 0; i < kTabCount; ++i) {
        UInt16 style;
        Str255 pstr;
        short tw, tx;
        if (i == ui->current_tab)
            style = ui->active ? kThemeTabFront : kThemeTabFrontInactive;
        else
            style = ui->active ? kThemeTabNonFront : kThemeTabNonFrontInactive;
        DrawThemeTab(&ui->tab_rects[i], style, kThemeTabNorth, NULL, 0);
        UseThemeFont(kThemeSmallSystemFont, smSystemScript);
        TextFace(i == ui->current_tab ? bold : normal);
        RGBForeColor(ui->active ? &black : &dim);
        gt_cstr_to_pstr(kTabTitles[i], pstr);
        tw = StringWidth(pstr);
        tx = (short)(ui->tab_rects[i].left + ((ui->tab_rects[i].right - ui->tab_rects[i].left) - tw) / 2);
        MoveTo(tx, (short)(ui->tab_rects[i].bottom - 6));
        DrawString(pstr);
    }
    TextFace(normal);

    /* Tab content */
    if (ui->current_tab == kTabGeneral) {
        Rect g1, g2;
        SetRect(&g1, 28, 92, 536, 184);
        draw_group_box(&g1, "Mac Identity", ui->active);

        UseThemeFont(kThemeSmallSystemFont, smSystemScript);
        TextFace(bold);
        RGBForeColor(ui->active ? &black : &dim);
        draw_cstr(42, 126, "Mac Name:");
        TextFace(normal);

        /* Platinum recessed EditText field + TextEdit + focus ring */
        RGBBackColor(&white);
        EraseRect(&ui->name_frame_rect);
        RGBForeColor(&black);
        if (ui->name_te) {
            Rect vr = (*ui->name_te)->viewRect;
            TEUpdate(&vr, ui->name_te);
        }
        RGBBackColor(&pane_bg);
        DrawThemeEditTextFrame(&ui->name_frame_rect,
                               (ui->active && connected) ? kThemeStateActive : kThemeStateInactive);
        if (ui->name_focused && ui->active)
            DrawThemeFocusRect(&ui->name_frame_rect, true);

        RGBForeColor(ui->active ? &muted : &dim);
        draw_cstr_clipped(42, 155, 524,
                          "Updates SheepStation's Mac List and window title immediately.");
        draw_cstr_clipped(42, 172, 524,
                          connected ? "Host Link: Connected (live sync active)"
                                    : "Host Link: Standalone (read-only status)");

        SetRect(&g2, 28, 198, 536, 336);
        draw_group_box(&g2, "Quick Toggles (Take Effect Immediately)", ui->active);
        {
            Boolean can_audio = ui->active && connected && ((d0 & kFlagCanToggleAudioMute) != 0);
            Boolean can_res   = ui->active && connected && ((d0 & kFlagCanToggleResLock) != 0);
            Boolean can_prev  = ui->active && connected && ((d0 & kFlagCanTogglePreview) != 0);
            UseThemeFont(kThemeSystemFont, smSystemScript);
            TextFace(normal);
            RGBForeColor(can_audio ? &black : &dim);
            draw_cstr_clipped(64, 239, 520, "Mute host sound for this Mac");
            RGBForeColor(can_res ? &black : &dim);
            draw_cstr_clipped(64, 273, 520, "Lock display resolution (pause auto-resize)");
            RGBForeColor(can_prev ? &black : &dim);
            draw_cstr_clipped(64, 307, 520, "Open printed PDFs in Preview");
        }
    } else if (ui->current_tab == kTabHardware) {
        Rect g1, g2;
        const char *vm_s = (vm_mode == 1u) ? "Off" : (vm_mode == 2u) ? "On" : "Follow Mac OS";
        const char *disp_s = !supported ? "Unavailable" :
            (d0 & kFlagDynamicResize)
                ? ((d0 & kFlagResolutionLocked) ? "Dynamic Resize (Locked)" : "Dynamic Resize (Unlocked)")
                : "Fixed Resolution";
        const char *snd_s = !supported ? "Unavailable" :
            (d0 & kFlagHostAudioMuted) ? "Host Audio Muted" : "Host Audio Active";
        const char *tick_labels[4] = { "64 MB", "128 MB", "256 MB", "512 MB" };
        /* Aligned to the 4 tick centers along slider_ram (left=48, right=396, thumb inset ~9px) */
        const short tick_x[4] = { 57, 167, 277, 387 };

        SetRect(&g1, 28, 92, 536, 206);
        draw_group_box(&g1, "Mac Memory", ui->active);

        UseThemeFont(kThemeSmallSystemFont, smSystemScript);
        /* Draw the two inner tick marks (128 MB, 256 MB) matching Appearance Manager's
         * outer 64 MB / 512 MB ticks so all 4 discrete RAM steps have uniform Platinum ticks. */
        {
            RGBColor tick_col = ui->active ? muted : dim;
            RGBForeColor(&tick_col);
            MoveTo(tick_x[1], 134); LineTo(tick_x[1], 139);
            MoveTo(tick_x[2], 134); LineTo(tick_x[2], 139);
        }
        for (i = 0; i < 4; ++i) {
            Str255 pstr;
            short tw;
            Boolean step_ok = connected && ram_index_allowed(ram_mask, i);
            Boolean is_selected = (kRamStepsMb[i] == cfg_ram);
            gt_cstr_to_pstr(tick_labels[i], pstr);
            tw = StringWidth(pstr);
            TextFace(is_selected ? bold : normal);
            RGBForeColor((ui->active && (step_ok || is_selected)) ? &black : &dim);
            MoveTo((short)(tick_x[i] - tw / 2), 156);
            DrawString(pstr);
        }
        TextFace(normal);

        if (cfg_ram != run_ram) {
            snprintf(buf, sizeof buf, "Running: %lu MB  -  Next Start: %lu MB (restart required)",
                     (unsigned long)run_ram, (unsigned long)cfg_ram);
        } else {
            snprintf(buf, sizeof buf, "Active: %lu MB  -  Virtual Memory: %s",
                     (unsigned long)run_ram, vm_s);
        }
        RGBForeColor(ui->active ? &black : &dim);
        draw_cstr_clipped(42, 177, 524, buf);

        RGBForeColor(ui->active ? &muted : &dim);
        if (!connected) {
            draw_cstr_clipped(42, 194, 524, "Launch from SheepStation to adjust next-start RAM.");
        } else if (count_bits4(ram_mask) <= 1) {
            draw_cstr_clipped(42, 194, 524, "256 MB fixed for this Mac's ROM or architecture.");
        } else if (!ram_index_allowed(ram_mask, 0)) {
            draw_cstr_clipped(42, 194, 524, "Takes effect on restart (64 MB needs Virtual Memory Off/Auto).");
        } else {
            draw_cstr_clipped(42, 194, 524, "Drag slider to set RAM for next restart.");
        }

        SetRect(&g2, 28, 220, 536, 336);
        draw_group_box(&g2, "Display, Input & Sound", ui->active);
        draw_status_row(42, 108, 404, 250, "Display:", disp_s, ui->active);
        snprintf(buf, sizeof buf, "%s - Capture Speed %lu%%",
                 (d0 & kFlagClipboardEnabled) ? "Clipboard Shared" : "Clipboard Off",
                 (unsigned long)scale_pct);
        draw_status_row(42, 108, 404, 282, "Input:", supported ? buf : "Unavailable", ui->active);
        draw_status_row(42, 108, 404, 314, "Sound:", snd_s, ui->active);
    } else {
        Rect g1, g2;
        const char *net_s = !supported ? "Unavailable" :
            (net_mode == 1u) ? "Internet (NAT)" :
            (net_mode == 2u) ? "VDE Bridge" :
            (net_mode == 3u) ? "Custom Ethernet" : "Off";
        const char *ssl_s = !supported ? "Unavailable" :
            (d0 & kFlagSheepSslEffective) ? "On (modern HTTPS enabled)" : "Off";
        const char *prn_s = !supported ? "Unavailable" :
            !(d0 & kFlagPrinterEffective) ? "Off" :
            !(d0 & kFlagGhostscriptAvail) ? "Converter needed (install in Host Settings)" :
            (d0 & kFlagPrinterOpenPreview) ? "Ready (Open in Preview: On)" : "Ready (Open in Preview: Off)";
        const char *sf_s = !supported ? "Unavailable" :
            (d0 & kFlagSharedFolderConfig) ? "Configured (Unix volume)" : "Not configured";

        SetRect(&g1, 28, 92, 536, 214);
        draw_group_box(&g1, "Networking & Printing", ui->active);
        draw_status_row(42, 126, 402, 124, "Network:", net_s, ui->active);
        draw_status_row(42, 126, 402, 152, "SheepSSL:", ssl_s, ui->active);
        draw_status_row(42, 126, 402, 180, "PDF Printer:", prn_s, ui->active);
        RGBForeColor(ui->active ? &muted : &dim);
        draw_cstr_clipped(42, 202, 524, "Open Networking... to configure NAT, VDE, SheepSSL, and PDF Printer.");

        SetRect(&g2, 28, 228, 536, 336);
        draw_group_box(&g2, "Shared Folder & Host Settings", ui->active);
        draw_status_row(42, 134, 396, 264, "Shared Folder:", sf_s, ui->active);
        draw_status_row(42, 134, 396, 300, "Mac Settings:", "Notes, disks & startup options", ui->active);
    }

    /* Draw tab-interior controls on the #EEEEEE tab pane background so checkboxes,
     * slider, and buttons blend seamlessly without #DDDDDD background strips; then
     * restore the #DDDDDD dialog background for the persistent bottom action bar. */
    RGBBackColor(&pane_bg);
    RGBForeColor(&black);
    if (ui->current_tab == kTabGeneral) {
        if (ui->btn_apply_name) Draw1Control(ui->btn_apply_name);
        if (ui->cb_audio) Draw1Control(ui->cb_audio);
        if (ui->cb_reslock) Draw1Control(ui->cb_reslock);
        if (ui->cb_preview) Draw1Control(ui->cb_preview);
    } else if (ui->current_tab == kTabHardware) {
        if (ui->slider_ram) Draw1Control(ui->slider_ram);
        if (ui->btn_memory) Draw1Control(ui->btn_memory);
        if (ui->btn_display) Draw1Control(ui->btn_display);
        if (ui->btn_input) Draw1Control(ui->btn_input);
        if (ui->btn_sound) Draw1Control(ui->btn_sound);
    } else {
        if (ui->btn_network) Draw1Control(ui->btn_network);
        if (ui->btn_shared) Draw1Control(ui->btn_shared);
        if (ui->btn_general) Draw1Control(ui->btn_general);
    }

    SetThemeWindowBackground(
        ui->window,
        ui->active ? kThemeBrushDialogBackgroundActive : kThemeBrushDialogBackgroundInactive,
        false);
    RGBForeColor(&black);
    if (ui->btn_install) Draw1Control(ui->btn_install);
    if (ui->btn_refresh) Draw1Control(ui->btn_refresh);
    if (ui->btn_close) Draw1Control(ui->btn_close);
}

static void show_install_modal(SettingsUI *ui)
{
    AlertStdAlertParamRec params;
    SInt16 hit = 0;
    OSErr err;

    if (!gt_boot_volume_is_writable()) {
        StandardAlert(
            kAlertStopAlert,
            "\pStartup disk is read-only.",
            "\pCannot install or remove SheepStation Settings while started from a locked disc. Start up from your Mac OS 9.2.2 hard disk first.",
            NULL, &hit);
        return;
    }

    memset(&params, 0, sizeof params);
    params.movable = true;
    params.cancelButton = kAlertStdAlertCancelButton;
    params.position = kWindowDefaultPosition;

    if (ui->installed_any) {
        FSSpec cp_spec, am_spec;
        Boolean cp_self = false, am_self = false;
        Boolean has_cp = check_installed_in('ctrl', &cp_spec, &cp_self);
        Boolean has_am = check_installed_in('amnu', &am_spec, &am_self);

        params.defaultText = "\pRemove";
        params.cancelText = "\pCancel";
        params.defaultButton = kAlertStdAlertOKButton;

        StandardAlert(
            kAlertCautionAlert,
            "\pRemove installed SheepStation Settings?",
            "\pDeletes the installed copy from Control Panels and/or Apple Menu Items. You can reinstall anytime from the Guest Tools disc.",
            &params, &hit);
        if (hit != kAlertStdAlertOKButton) return;

        if ((has_cp && cp_self) || (has_am && am_self)) {
            StandardAlert(
                kAlertNoteAlert,
                "\pCurrently running from the installed copy",
                "\pQuit SheepStation Settings, then drag it from Control Panels or Apple Menu Items to the Trash.",
                NULL, &hit);
            return;
        }
        err = noErr;
        if (has_cp) err = FSpDelete(&cp_spec);
        if (err == noErr && has_am) err = FSpDelete(&am_spec);
        if (err == noErr)
            snprintf(ui->banner, sizeof ui->banner, "Removed installed copy from your startup disk.");
        else
            snprintf(ui->banner, sizeof ui->banner, "Could not remove installed copy (err %d).", (int)err);
        refresh_install_state(ui);
        return;
    }

    params.defaultText = "\pControl Panels";
    params.cancelText = "\pCancel";
    params.otherText = "\pApple Menu";
    params.defaultButton = kAlertStdAlertOKButton;

    StandardAlert(
        kAlertNoteAlert,
        "\pInstall SheepStation Settings on your Mac?",
        "\pCopies this self-contained application onto your startup disk so it keeps working after you eject Guest Tools (no extensions or INITs). Control Panels items also appear in Apple Menu -> Control Panels.",
        &params, &hit);

    if (hit == kAlertStdAlertOKButton) {
        err = copy_self_to_folder('ctrl');
        if (err == noErr)
            snprintf(ui->banner, sizeof ui->banner, "Installed in System Folder:Control Panels.");
        else
            snprintf(ui->banner, sizeof ui->banner, "Install to Control Panels failed (err %d).", (int)err);
    } else if (hit == kAlertStdAlertOtherButton) {
        err = copy_self_to_folder('amnu');
        if (err == noErr)
            snprintf(ui->banner, sizeof ui->banner, "Installed in System Folder:Apple Menu Items.");
        else
            snprintf(ui->banner, sizeof ui->banner, "Install to Apple Menu failed (err %d).", (int)err);
    }
    refresh_install_state(ui);
}

static void trigger_open(SettingsUI *ui, const char *section, const char *label)
{
    UInt32 res = request_open_section(section);
    if (res == kResAccepted)
        snprintf(ui->banner, sizeof ui->banner, "Opened %s in SheepStation on your Mac.", label);
    else if (res == kResRateLimited)
        snprintf(ui->banner, sizeof ui->banner, "Please wait a moment before opening Settings again.");
    else
        snprintf(ui->banner, sizeof ui->banner, "Could not reach SheepStation (launch from app).");
}

static void trigger_toggle(SettingsUI *ui, ControlHandle cb, const char *key, const char *label)
{
    Boolean want = (GetControlValue(cb) == 0);
    UInt32 res = request_set_toggle(key, want);
    if (res == kResAccepted) {
        SetControlValue(cb, want ? 1 : 0);
        snprintf(ui->banner, sizeof ui->banner, "%s: %s.", label, want ? "On" : "Off");
        ui->pending_reconcile = true;
        ui->next_poll = TickCount() + 12;
    } else if (res == kResRateLimited) {
        snprintf(ui->banner, sizeof ui->banner, "Please slow down toggling settings.");
    } else {
        snprintf(ui->banner, sizeof ui->banner, "%s is unavailable in this configuration.", label);
    }
}

static void trigger_apply_name(SettingsUI *ui)
{
    char cur[kGsNameMaxLen + 1];
    char trimmed[kGsNameMaxLen + 1];
    UInt32 res;
    get_te_text_cstr(ui->name_te, cur, sizeof cur);
    trim_name_copy(cur, trimmed, sizeof trimmed);
    if (trimmed[0] == '\0') {
        snprintf(ui->banner, sizeof ui->banner, "Mac Name cannot be empty.");
        return;
    }
    res = request_set_vm_name(trimmed);
    if (res == kResAccepted) {
        /* Keep host_vm_name un-overwritten until host confirms via RPC_METHOD_SYNC_GUEST_NAME;
         * pending_reconcile ensures we re-sync cleanly even if the host rejects the request. */
        set_te_text_cstr(ui, trimmed);
        ui->name_dirty = false;
        update_apply_button_state(ui);
        snprintf(ui->banner, sizeof ui->banner, "Renamed Mac to \"%s\".", trimmed);
        ui->pending_reconcile = true;
        ui->next_poll = TickCount() + 12;
    } else if (res == kResRateLimited) {
        snprintf(ui->banner, sizeof ui->banner, "Please wait a moment before renaming again.");
    } else {
        snprintf(ui->banner, sizeof ui->banner, "Could not rename Mac (check characters or host link).");
    }
}

static void trigger_ram_slider(SettingsUI *ui)
{
    int idx = GetControlValue(ui->slider_ram);
    UInt32 ram_mask = (ui->status.d3 >> 16) & 0x0fu;
    UInt32 cur_cfg = (ui->status.d1 >> 16) & 0xffffu;
    UInt32 want_mb;
    UInt32 res;

    if (idx < 0) idx = 0;
    if (idx > 3) idx = 3;
    want_mb = kRamStepsMb[idx];

    if (!ram_index_allowed(ram_mask, idx)) {
        SetControlValue(ui->slider_ram, (short)ram_mb_to_slider_index(cur_cfg ? cur_cfg : 256u));
        if (idx == 0)
            snprintf(ui->banner, sizeof ui->banner, "64 MB requires Virtual Memory set to Off or Auto.");
        else
            snprintf(ui->banner, sizeof ui->banner, "%lu MB is not available for this Mac.", (unsigned long)want_mb);
        return;
    }
    if (!ui->pending_reconcile && want_mb == cur_cfg)
        return;

    res = request_set_ram_mb(want_mb);
    if (res == kResAccepted) {
        snprintf(ui->banner, sizeof ui->banner, "Mac Memory set to %lu MB for next restart.",
                 (unsigned long)want_mb);
        ui->pending_reconcile = true;
        ui->next_poll = TickCount() + 12;
    } else if (res == kResRateLimited) {
        SetControlValue(ui->slider_ram, (short)ram_mb_to_slider_index(cur_cfg ? cur_cfg : 256u));
        snprintf(ui->banner, sizeof ui->banner, "Please wait a moment before changing memory again.");
    } else {
        SetControlValue(ui->slider_ram, (short)ram_mb_to_slider_index(cur_cfg ? cur_cfg : 256u));
        snprintf(ui->banner, sizeof ui->banner, "Could not stage %lu MB (check host link).",
                 (unsigned long)want_mb);
    }
}

static void handle_mouse_down(SettingsUI *ui, const EventRecord *ev)
{
    WindowPtr hit_win = NULL;
    short part = FindWindow(ev->where, &hit_win);

    if (part == inMenuBar) {
        long choice = MenuSelect(ev->where);
        short menu_id = (short)((choice >> 16) & 0xffff);
        short item = (short)(choice & 0xffff);
        if (menu_id == 128 && item > 0) {
            Str255 da_name;
            GetMenuItemText(GetMenuHandle(128), item, da_name);
            OpenDeskAcc(da_name);
        }
        HiliteMenu(0);
        return;
    }
    if (hit_win != ui->window) return;

    if (part == inDrag) {
        DragWindow(ui->window, ev->where, &qd.screenBits.bounds);
        return;
    }
    if (part == inGoAway) {
        if (TrackGoAway(ui->window, ev->where))
            ui->done = true;
        return;
    }
    if (part == inContent) {
        Point local = ev->where;
        ControlHandle ctl = NULL;
        short ctl_part;
        int i;

        SetPort(ui->window);
        GlobalToLocal(&local);

        /* Check tabs first */
        for (i = 0; i < kTabCount; ++i) {
            if (PtInRect(local, &ui->tab_rects[i])) {
                if (i != ui->current_tab) {
                    ui->current_tab = i;
                    apply_tab_visibility(ui);
                    sync_controls(ui);
                    InvalRect(&ui->window->portRect);
                }
                return;
            }
        }

        /* Check inline Mac Name EditText field on General tab */
        if (ui->current_tab == kTabGeneral && PtInRect(local, &ui->name_frame_rect)) {
            Boolean connected = ui->status.supported && ((ui->status.d0 & kFlagHostConnected) != 0);
            if (connected && ui->name_te) {
                set_name_focus(ui, true);
                begin_te_port(ui);
                TEClick(local, (ev->modifiers & shiftKey) != 0, ui->name_te);
                end_te_port(ui);
            }
            return;
        }

        /* Full-row label hit-testing on General tab so clicking the text label next to
         * each compact checkbox toggles it just like a standard Mac OS 9 checkbox. */
        if (ui->current_tab == kTabGeneral) {
            Rect row_audio, row_res, row_prev;
            Boolean connected = ui->status.supported && ((ui->status.d0 & kFlagHostConnected) != 0);
            SetRect(&row_audio, 60, 224, 510, 246);
            SetRect(&row_res,   60, 258, 510, 280);
            SetRect(&row_prev,  60, 292, 510, 314);
            if (PtInRect(local, &row_audio) && connected && (ui->status.d0 & kFlagCanToggleAudioMute)) {
                set_name_focus(ui, false);
                trigger_toggle(ui, ui->cb_audio, "audio_mute", "Host sound mute");
                InvalRect(&ui->window->portRect);
                return;
            }
            if (PtInRect(local, &row_res) && connected && (ui->status.d0 & kFlagCanToggleResLock)) {
                set_name_focus(ui, false);
                trigger_toggle(ui, ui->cb_reslock, "resolution_lock", "Lock display resolution");
                InvalRect(&ui->window->portRect);
                return;
            }
            if (PtInRect(local, &row_prev) && connected && (ui->status.d0 & kFlagCanTogglePreview)) {
                set_name_focus(ui, false);
                trigger_toggle(ui, ui->cb_preview, "printer_open_preview", "Open printed PDFs in Preview");
                InvalRect(&ui->window->portRect);
                return;
            }
        }

        ctl_part = FindControl(local, ui->window, &ctl);
        if (ctl == NULL || ctl_part == 0) {
            set_name_focus(ui, false);
            return;
        }
        if (ctl != ui->btn_apply_name)
            set_name_focus(ui, false);

        if (ctl == ui->slider_ram) {
            short before_val = GetControlValue(ctl);
            short hit_part = TrackControl(ctl, local, (ControlActionUPP)-1);
            short after_val = GetControlValue(ctl);
            if (hit_part != 0) {
                /* Clicking on the track (outside the thumb) in Classic Appearance Manager
                 * may not jump the thumb unless a page action runs; map track clicks directly
                 * to the nearest discrete RAM step (0..3) so both dragging and clicking work. */
                if (after_val == before_val) {
                    Rect sr = (*ctl)->contrlRect;
                    long span = (long)(sr.right - sr.left - 18);
                    long rel = (long)(local.h - (sr.left + 9));
                    int step;
                    if (rel < 0) rel = 0;
                    if (rel > span) rel = span;
                    step = (span > 0) ? (int)((rel * 3 + span / 2) / span) : before_val;
                    if (step < 0) step = 0;
                    if (step > 3) step = 3;
                    SetControlValue(ctl, (short)step);
                }
                trigger_ram_slider(ui);
                InvalRect(&ui->window->portRect);
            }
            return;
        }

        if (TrackControl(ctl, local, NULL) == 0) return;

        if (ctl == ui->btn_close) {
            ui->done = true;
        } else if (ctl == ui->btn_refresh) {
            ui->banner[0] = '\0';
            ui->pending_reconcile = false;
            fetch_status(&ui->status);
            sync_controls_ex(ui, true);
            InvalRect(&ui->window->portRect);
        } else if (ctl == ui->btn_install) {
            show_install_modal(ui);
            InvalRect(&ui->window->portRect);
        } else if (ctl == ui->btn_apply_name) {
            trigger_apply_name(ui);
            InvalRect(&ui->window->portRect);
        } else if (ctl == ui->cb_audio) {
            trigger_toggle(ui, ui->cb_audio, "audio_mute", "Host sound mute");
            InvalRect(&ui->window->portRect);
        } else if (ctl == ui->cb_reslock) {
            trigger_toggle(ui, ui->cb_reslock, "resolution_lock", "Lock display resolution");
            InvalRect(&ui->window->portRect);
        } else if (ctl == ui->cb_preview) {
            trigger_toggle(ui, ui->cb_preview, "printer_open_preview", "Open printed PDFs in Preview");
            InvalRect(&ui->window->portRect);
        } else if (ctl == ui->btn_network) {
            trigger_open(ui, "network", "Networking & Printing");
            InvalRect(&ui->window->portRect);
        } else if (ctl == ui->btn_shared) {
            trigger_open(ui, "shared-folder", "Shared Folder");
            InvalRect(&ui->window->portRect);
        } else if (ctl == ui->btn_display) {
            trigger_open(ui, "display", "Display");
            InvalRect(&ui->window->portRect);
        } else if (ctl == ui->btn_input) {
            trigger_open(ui, "input", "Input");
            InvalRect(&ui->window->portRect);
        } else if (ctl == ui->btn_sound) {
            trigger_open(ui, "sound", "Sound");
            InvalRect(&ui->window->portRect);
        } else if (ctl == ui->btn_memory) {
            trigger_open(ui, "memory", "Mac Memory");
            InvalRect(&ui->window->portRect);
        } else if (ctl == ui->btn_general) {
            trigger_open(ui, "general", "General");
            InvalRect(&ui->window->portRect);
        }
    }
}

static void handle_key_down(SettingsUI *ui, const EventRecord *ev)
{
    unsigned char ch = (unsigned char)(ev->message & charCodeMask);
    Boolean cmd = (ev->modifiers & cmdKey) != 0;

    if (cmd && (ch == 'q' || ch == 'Q' || ch == 'w' || ch == 'W')) {
        ui->done = true;
        return;
    }

    if (ui->name_focused && ui->current_tab == kTabGeneral && ui->name_te) {
        if (cmd) {
            if (ch == 'a' || ch == 'A') {
                begin_te_port(ui);
                TESetSelect(0, (*ui->name_te)->teLength, ui->name_te);
                end_te_port(ui);
            } else if (ch == 'c' || ch == 'C') {
                begin_te_port(ui);
                TECopy(ui->name_te);
                end_te_port(ui);
                ZeroScrap();
                TEToScrap();
            } else if (ch == 'x' || ch == 'X') {
                begin_te_port(ui);
                TECut(ui->name_te);
                end_te_port(ui);
                ZeroScrap();
                TEToScrap();
                update_apply_button_state(ui);
            } else if (ch == 'v' || ch == 'V') {
                /* Read 'TEXT' from Desk Scrap, sanitize control chars/newlines, and clamp
                 * strictly to remaining kGsNameMaxLen capacity before inserting into TEHandle. */
                Handle scrap = NewHandle(0);
                if (scrap) {
                    long offset = 0;
                    long got = GetScrap(scrap, 'TEXT', &offset);
                    if (got > 0) {
                        char clean[kGsNameMaxLen + 1];
                        short sel_len = (short)((*ui->name_te)->selEnd - (*ui->name_te)->selStart);
                        long max_add = (long)kGsNameMaxLen - ((long)(*ui->name_te)->teLength - (long)sel_len);
                        long out_len = 0;
                        long i;
                        if (max_add < 0) max_add = 0;
                        HLock(scrap);
                        for (i = 0; i < got && out_len < max_add; ++i) {
                            unsigned char c = (unsigned char)(*scrap)[i];
                            if (c == '\r' || c == '\n') break;
                            if (c < 0x20 || c == 0x7f) continue;
                            clean[out_len++] = (char)c;
                        }
                        HUnlock(scrap);
                        if (out_len > 0 || sel_len > 0) {
                            begin_te_port(ui);
                            TEDelete(ui->name_te);
                            if (out_len > 0)
                                TEInsert(clean, out_len, ui->name_te);
                            end_te_port(ui);
                            update_apply_button_state(ui);
                        }
                    }
                    DisposeHandle(scrap);
                }
            }
            return;
        }
        if (ch == 0x0d || ch == 0x03) {
            /* Return / Enter commits Mac Name when EditText is focused. */
            trigger_apply_name(ui);
            InvalRect(&ui->window->portRect);
            return;
        }
        if (ch == 0x1b) {
            /* Escape reverts edits cleanly. */
            set_te_text_cstr(ui, ui->host_vm_name);
            ui->name_dirty = false;
            update_apply_button_state(ui);
            InvalRect(&ui->window->portRect);
            return;
        }
        if (ch == 0x08 || ch == 0x1c || ch == 0x1d) {
            /* Backspace and Left/Right arrow keys. */
            begin_te_port(ui);
            TEKey((char)ch, ui->name_te);
            end_te_port(ui);
            update_apply_button_state(ui);
            return;
        }
        if (ch >= 0x20 && ch != 0x7f) {
            short sel_len = (short)((*ui->name_te)->selEnd - (*ui->name_te)->selStart);
            if ((*ui->name_te)->teLength - sel_len < kGsNameMaxLen) {
                begin_te_port(ui);
                TEKey((char)ch, ui->name_te);
                end_te_port(ui);
                update_apply_button_state(ui);
            }
            return;
        }
        return;
    }

    if (ch == 0x1b || ch == 0x0d || ch == 0x03) {
        /* Escape, Return, or Enter activates the default Close button when not typing. */
        ui->done = true;
    } else if (ch == '1') {
        ui->current_tab = kTabGeneral;
        apply_tab_visibility(ui);
        sync_controls(ui);
        InvalRect(&ui->window->portRect);
    } else if (ch == '2') {
        ui->current_tab = kTabHardware;
        apply_tab_visibility(ui);
        sync_controls(ui);
        InvalRect(&ui->window->portRect);
    } else if (ch == '3') {
        ui->current_tab = kTabSharing;
        apply_tab_visibility(ui);
        sync_controls(ui);
        InvalRect(&ui->window->portRect);
    }
}

static ControlHandle add_button(WindowPtr win, short l, short t, short r, short b, ConstStr255Param title)
{
    Rect rect;
    SetRect(&rect, l, t, r, b);
    return NewControl(win, &rect, title, true, 0, 0, 1, pushButProc, 0);
}

static ControlHandle add_checkbox(WindowPtr win, short l, short t, short r, short b, ConstStr255Param title)
{
    Rect rect;
    SetRect(&rect, l, t, r, b);
    return NewControl(win, &rect, title, true, 0, 0, 1, checkBoxProc, 0);
}

int main(void)
{
    SettingsUI ui;
    Rect bounds, te_rect;
    Boolean is_default = true;
    short scr_w, scr_h, left, top;

    gt_init_toolbox();
    RegisterAppearanceClient();

    memset(&ui, 0, sizeof ui);
    ui.active = true;
    ui.current_tab = kTabGeneral;

    scr_w = (short)(qd.screenBits.bounds.right - qd.screenBits.bounds.left);
    scr_h = (short)(qd.screenBits.bounds.bottom - qd.screenBits.bounds.top);
    left = (short)(qd.screenBits.bounds.left + (scr_w - kWinWidth) / 2);
    top = (short)(qd.screenBits.bounds.top + 38 + (scr_h - 38 - kWinHeight) / 3);
    if (left < 8) left = 8;
    if (top < 42) top = 42;
    SetRect(&bounds, left, top, (short)(left + kWinWidth), (short)(top + kWinHeight));

    ui.window = NewCWindow(NULL, &bounds, "\pSheepStation Settings", true,
                           noGrowDocProc, (WindowPtr)-1, true, 0);
    if (!ui.window) return 1;

    SetPort(ui.window);
    CreateRootControl(ui.window, &ui.root);

    /* Tab & pane geometry */
    SetRect(&ui.pane_rect, 14, 73, 550, 350);
    SetRect(&ui.tab_rects[kTabGeneral], 24, 50, 122, 74);
    SetRect(&ui.tab_rects[kTabHardware], 124, 50, 234, 74);
    SetRect(&ui.tab_rects[kTabSharing], 236, 50, 396, 74);

    /* Tab 0: General — inline single-line Mac Name EditText + Apply + 3 live Quick Toggles */
    SetRect(&ui.name_frame_rect, 114, 112, 434, 132);
    te_rect = ui.name_frame_rect;
    InsetRect(&te_rect, 4, 3);
    {
        Rect dest_rect = te_rect;
        dest_rect.right = (short)(te_rect.left + 2000);
        UseThemeFont(kThemeSmallSystemFont, smSystemScript);
        ui.name_te = TENew(&dest_rect, &te_rect);
        if (ui.name_te) {
            (*ui.name_te)->crOnly = -1; /* single-line horizontal scroll, never wrap */
            TEAutoView(true, ui.name_te);
        }
    }
    ui.btn_apply_name = add_button(ui.window, 444, 112, 522, 132, "\pApply");
    /* Compact 16x16 checkboxes with empty titles so Appearance Manager does not paint
     * the #DDDDDD dialog background behind the text labels on the #EEEEEE tab pane. */
    ui.cb_audio = add_checkbox(ui.window, 42, 226, 58, 242, "\p");
    ui.cb_reslock = add_checkbox(ui.window, 42, 260, 58, 276, "\p");
    ui.cb_preview = add_checkbox(ui.window, 42, 294, 58, 310, "\p");

    /* Tab 1: Hardware — 4-step Mac Memory slider + Display/Input/Sound jumps */
    {
        Rect sr;
        SetRect(&sr, 48, 114, 396, 142);
        ui.slider_ram = NewControl(ui.window, &sr, "\p", true, 2, 0, 3,
                                   kControlSliderLiveTicksProc, 0);
    }
    ui.btn_memory  = add_button(ui.window, 412, 116, 522, 136, "\pMemory...");
    ui.btn_display = add_button(ui.window, 412, 236, 522, 256, "\pDisplay...");
    ui.btn_input   = add_button(ui.window, 412, 268, 522, 288, "\pInput...");
    ui.btn_sound   = add_button(ui.window, 412, 300, 522, 320, "\pSound...");

    /* Tab 2: Sharing & Network */
    ui.btn_network = add_button(ui.window, 412, 112, 522, 132, "\pNetworking...");
    ui.btn_shared  = add_button(ui.window, 404, 252, 522, 272, "\pShared Folder...");
    ui.btn_general = add_button(ui.window, 404, 288, 522, 308, "\pGeneral...");

    /* Persistent bottom action bar */
    ui.btn_install = add_button(ui.window, 14, 362, 148, 382, "\pInstall on Mac...");
    ui.btn_refresh = add_button(ui.window, 374, 362, 450, 382, "\pRefresh");
    ui.btn_close   = add_button(ui.window, 462, 362, 550, 382, "\pClose");
    if (ui.btn_close) {
        SetControlData(ui.btn_close, kControlEntireControl,
                       kControlPushButtonDefaultTag, sizeof is_default, &is_default);
    }

    fetch_status(&ui.status);
    apply_tab_visibility(&ui);
    sync_controls(&ui);
    ui.next_poll = TickCount() + kPollIntervalTicks;

    while (!ui.done) {
        EventRecord ev;
        if (WaitNextEvent(everyEvent, &ev, 10, NULL)) {
            switch (ev.what) {
                case mouseDown:
                    handle_mouse_down(&ui, &ev);
                    break;
                case keyDown:
                case autoKey:
                    handle_key_down(&ui, &ev);
                    break;
                case updateEvt:
                    if ((WindowPtr)ev.message == ui.window) {
                        BeginUpdate(ui.window);
                        draw_window(&ui);
                        EndUpdate(ui.window);
                    }
                    break;
                case activateEvt:
                    if ((WindowPtr)ev.message == ui.window) {
                        ui.active = (ev.modifiers & activeFlag) != 0;
                        if (!ui.active) set_name_focus(&ui, false);
                        sync_controls(&ui);
                        SetPort(ui.window);
                        InvalRect(&ui.window->portRect);
                    }
                    break;
                case osEvt:
                    if (((ev.message >> 24) & 0xff) == kSuspendResumeMessage) {
                        ui.active = (ev.message & kResumeFlag) != 0;
                        if (!ui.active) set_name_focus(&ui, false);
                        sync_controls(&ui);
                        SetPort(ui.window);
                        InvalRect(&ui.window->portRect);
                    }
                    break;
                default:
                    break;
            }
        }

        if (ui.name_focused && ui.active && ui.name_te) {
            begin_te_port(&ui);
            TEIdle(ui.name_te);
            end_te_port(&ui);
        }

        if ((long)(TickCount() - ui.next_poll) >= 0) {
            GuestStatus latest;
            Boolean reconcile = ui.pending_reconcile;
            ui.pending_reconcile = false;
            fetch_status(&latest);
            if (reconcile ||
                latest.supported != ui.status.supported ||
                latest.d0 != ui.status.d0 ||
                latest.d1 != ui.status.d1 ||
                latest.d3 != ui.status.d3 ||
                latest.gen != ui.status.gen) {
                ui.status = latest;
                sync_controls_ex(&ui, reconcile);
                SetPort(ui.window);
                InvalRect(&ui.window->portRect);
            }
            ui.next_poll = TickCount() + kPollIntervalTicks;
        }
    }

    if (ui.name_te) TEDispose(ui.name_te);
    DisposeWindow(ui.window);
    return 0;
}
