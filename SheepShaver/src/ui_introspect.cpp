#include <chrono>
#include "ui_introspect.h"
#include "ui_introspect_text.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>
#include <deque>
#include "include/hle_guest_span.h"
#include "include/vm_guest_buffer.h"
#include "include/ns_ui_snapshot_mailbox.h"
#include "include/ns_wp3_phase.h"
#include <unistd.h>
#ifndef NS_UI_INTROSPECT_OFFLINE_HARNESS
#include <mutex>
#include "include/seamless_regions.h"
extern bool EmulOpGuestDesktopReady(void) __attribute__((weak));
#if defined(EMULATED_PPC) && EMULATED_PPC
extern "C" bool ns_cpu_execution_tls_active(void) __attribute__((weak));
extern "C" volatile uint32_t ns_s1_low_armed __attribute__((weak));
extern "C" uint64 ns_m18_natmem_emu_base __attribute__((weak));
#endif
#endif

// Optional snapshots must refuse unreadable guest bytes rather than borrow an
// unsized pointer or terminate the guest. Copies live only in this host-owned
// serialization frame; a new guest call cannot turn them into stale aliases.
struct UIReadRefused { uint32 address, length; };
static thread_local std::deque<std::vector<uint8>> ui_read_copies;
static thread_local size_t ui_read_total = 0;
struct UIReadScope {
    UIReadScope() { ui_read_copies.clear(); ui_read_total = 0; }
    ~UIReadScope() { ui_read_copies.clear(); ui_read_total = 0; }
};
static const uint8 *ui_read_span(uint32 address, uint32 length) {
    // Bound total retained host memory and visits, including malformed linked
    // structures. A zero-length string needs no guest read or fabricated byte.
    static const uint8 empty = 0;
    if (!length) return &empty;
    if (uint64_t(address)+length > 0x100000000ULL || length > 1048576 ||
        ui_read_total+length > 1048576 || ui_read_copies.size() >= 65536)
        throw UIReadRefused{address,length};
    ui_read_copies.emplace_back(length);
    std::vector<uint8> &copy = ui_read_copies.back();
    for (uint32 done=0; done<length;) {
        const uint32 ea=address+done;
        const uint32 page_left=4096-(ea&4095);
        const uint32 chunk=(length-done)<page_left ? length-done : page_left;
        // Each page is copied before another helper call. Disjoint physical
        // frames are valid guest strings; they are never one borrowed pointer.
        const uint8 *guest = ns_hle_guest_span_access(NS_HLE_SITE_UI_SNAPSHOT,
                ea, chunk, VMGB_ACCESS_READ);
        if (!guest) throw UIReadRefused{ea,chunk};
        memcpy(copy.data()+done,guest,chunk);
        done += chunk;
    }
    ui_read_total += length;
    return copy.data();
}
static uint32 ui_read_word(uint32 address, uint32 length) {
    const uint8 *bytes = ui_read_span(address,length);
    uint32 value = 0;
    for (uint32 i=0; i<length; ++i) value = (value<<8)|bytes[i];
    return value;
}
static uint8 ui_read_1(uint32 a) { return ui_read_word(a,1); }
static uint16 ui_read_2(uint32 a) { return ui_read_word(a,2); }
static uint32 ui_read_4(uint32 a) { return ui_read_word(a,4); }

// --- low-mem globals + WindowRecord offsets (see plan's offset table) ---
enum {
    kWindowList = 0x09D6,
    kCrsrPin    = 0x0834,   // Rect = screen bounds
    kTicks      = 0x016A,
    kSysVersion = 0x015A,
    kDSErrCode  = 0x0AF0,   // ROM SysError code; 0000/ffff can be initialization, not an error
    kCurApName  = 0x0910,   // Str31: current Mac OS foreground application name (advisory sample)
    kDAStrings  = 0x0AA0,   // 4 consecutive StringHandles for ParamText ^0-^3 (GetString substitution)
    kHiliteRGB  = 0x0DA0,   // RGBColor (3 x big-endian uint16 R,G,B): the low-memory highlight colour
};
enum {                       // offsets within a WindowRecord (GrafPort = 0x6C)
    kWinKind   = 0x6C,       // int16; 2 = dialogKind
    kWinVisible= 0x6E,       // byte
    kWinHilited= 0x6F,       // byte (the real "active" bit)
    kWinStruc  = 0x72,       // RgnHandle
    kWinCont   = 0x76,       // RgnHandle
    kWinDefProc= 0x7E,       // WDEF handle; high byte = GetWVariant code
    kWinTitleH = 0x86,       // StringHandle
    kWinNext   = 0x90,       // WindowPeek
    kWinRefCon = 0x98,       // int32
};
enum { kDlgItems = 0x9C, kDlgDefItem = 0xA8 };   // DialogRecord fields, past the 0x9C WindowRecord
enum { kDlgTextH = 0xA0, kDlgEditField = 0xA4 }; // DialogRecord: focused-edit TEHandle + item# (0-based, -1=none)
enum { kWinControlList = 0x8C };                  // WindowRecord.controlList (ControlHandle = head of chain)

// ControlRecord offsets (#1046): shared by dialog control-state and the non-dialog control-list walk.
enum {
    kCtrlOwner  = 0x04,      // WindowPtr (contrlOwner) -- must equal the window we walked from
    kCtrlRect   = 0x08,      // Rect (contrlRect): top,left,bottom,right (int16 each)
    kCtrlVis    = 0x10,      // byte (contrlVis) -- 0 = HideControl'd
    kCtrlHilite = 0x11,      // byte (contrlHilite) -- 255 = dimmed/disabled
    kCtrlValue  = 0x12,      // int16 (contrlValue)
    kCtrlMin    = 0x14,      // int16 (contrlMin)
    kCtrlMax    = 0x16,      // int16 (contrlMax)
    kCtrlData   = 0x1C,      // Handle (contrlData); standard popup CDEF -> PopupPrivateData
    kCtrlTitle  = 0x28,      // Str255 (contrlTitle)
};
enum { kTERecLength = 0x3c, kTERecHText = 0x3e };   // TERecord: teLength (int16), hText (Handle)

// A ControlRecord read local rect must look plausible even when HideDialogItem has shifted it by
// +16384 (the classic hidden-item convention -- see docs/UI-INTROSPECTION.md). The old +-4096/8192
// bound predates that finding and would silently reject every legitimately-hidden control.
static bool control_rect_sane(int16 t, int16 l, int16 b, int16 r) {
    return !(b <= t || r <= l || t < -4096 || l < -4096 || b > 0x7fff || r > 0x7fff);
}

struct Rect16 { int16 top, left, bottom, right; bool ok; };

// Validate a non-empty [start, start + bytes) extent against 32-bit wrap and mapped guest bounds.
// Placed before optional derefs so wrap/OOB is rejected without touching [HLE-GUEST-SPAN] counters;
// multi-page gaps inside a valid endpoint span still fail closed via ui_read_span() / UIReadRefused.
static bool ui_extent_ok(uint32 start, uint32 bytes) {
    if (bytes == 0 || start > 0xffffffffu - (bytes - 1)) return false;
    return guest_range_ok(start) && guest_range_ok(start + bytes - 1);
}

// Read the main screen's pixel depth from the main GDevice via low-mem MainDevice ($08A4).
// Returns a sane depth (one of 1,2,4,8,16,32) or 0 if any deref fails or the value is garbage.
// Offsets: GDHandle@0x08A4 -> GDevice; gdPMap (PixMapHandle) @ GDevice+0x16;
// PixMap -> pixelSize (int16) @ PixMap+0x20. These are standard Mac toolbox structs.
static int read_screen_depth() {
    try {
        uint32 gdH = ui_read_4(0x08A4);                 // MainDevice (GDHandle)
        if (!gdH || !guest_ptr_ok(gdH) || !ui_extent_ok(gdH, 4)) return 0;
        uint32 gd = ui_read_4(gdH);                     // -> GDevice
        if (!gd || !guest_ptr_ok(gd) || !ui_extent_ok(gd, 0x1A)) return 0;
        uint32 pmH = ui_read_4(gd + 0x16);              // gdPMap (PixMapHandle)
        if (!pmH || !guest_ptr_ok(pmH) || !ui_extent_ok(pmH, 4)) return 0;
        uint32 pm = ui_read_4(pmH);                     // -> PixMap
        if (!pm || !guest_ptr_ok(pm) || !ui_extent_ok(pm, 0x22)) return 0;
        int d = (int16)ui_read_2(pm + 0x20);            // pixelSize
        if (d==1||d==2||d==4||d==8||d==16||d==32) return d;
    } catch (const UIReadRefused &) {
        return 0;
    }
    return 0;                                          // not a sane depth -> placeholder
}

// Read a Region handle's bounding box (global coords). ok=false if any deref is wild.
static Rect16 region_bbox(uint32 rgnHandle) {
    Rect16 r = {0,0,0,0,false};
    if (!rgnHandle || !guest_ptr_ok(rgnHandle) || !ui_extent_ok(rgnHandle, 4)) return r;
    try {
        uint32 ptr = ui_read_4(rgnHandle);            // master pointer
        if (!ptr || !guest_ptr_ok(ptr) || !ui_extent_ok(ptr, 10)) return r;
        r.top    = (int16)ui_read_2(ptr + 2);
        r.left   = (int16)ui_read_2(ptr + 4);
        r.bottom = (int16)ui_read_2(ptr + 6);
        r.right  = (int16)ui_read_2(ptr + 8);
        r.ok = true;
    } catch (const UIReadRefused &) {
        return Rect16{0,0,0,0,false};
    }
    return r;
}

// Read CurApName ($0910, Pascal Str31) as a passive, point-in-time advisory sample.
// Fails closed to false ("frontApp":null) on unmapped memory, invalid Str31 length,
// or control bytes (< 32); never asserts foreground authority, modality, or shutdown readiness.
static bool read_cur_ap_name_utf8(std::string &out) {
    if (!guest_ptr_ok(kCurApName)) return false;
    try {
        uint8 ap_len = ui_read_1(kCurApName);
        if (ap_len == 0 || ap_len > 31) return false;
        if (!guest_range_ok(kCurApName + ap_len)) return false;
        const uint8 *s = ui_read_span(kCurApName + 1, ap_len);
        std::string raw;
        raw.reserve(ap_len);
        for (uint8 i = 0; i < ap_len; ++i) {
            uint8 c = s[i];
            if (c < 32) return false;
            raw.push_back((char)c);
        }
        out = macroman_to_utf8(raw);
        return true;
    } catch (const UIReadRefused &) {
        return false;
    }
}

// Returns the MacRoman-decoded title; sets *valid=false on a wild/garbage read (the caller marks
// the window suspect). An untitled window is a VALID empty title (*valid stays true).
static std::string window_title(uint32 win, bool *valid) {
    *valid = true;
    uint32 hdl = ui_read_4(win + kWinTitleH);
    if (!hdl) return "";
    if (!guest_ptr_ok(hdl) || !ui_extent_ok(hdl, 4)) { *valid = false; return ""; }
    try {
        uint32 ptr = ui_read_4(hdl);
        if (!ptr) return "";
        if (!guest_ptr_ok(ptr)) { *valid = false; return ""; }
        int len = ui_read_1(ptr);
        if (len > 63 || !ui_extent_ok(ptr, 1u + (uint32)len)) { *valid = false; return ""; }
        const uint8 *s = ui_read_span(ptr, len+1);
        std::string raw;
        for (int i = 0; i < len; i++) {
            uint8 c = s[1 + i];
            if (c < 32) { *valid = false; return ""; }   // control byte in a title = junk read
            raw.push_back((char)c);
        }
        return macroman_to_utf8(raw);
    } catch (const UIReadRefused &) {
        *valid = false;
        return "";
    }
}

static void append_rect(std::string &j, const char *key, const Rect16 &r) {
    char b[160];
    snprintf(b, sizeof(b),
        "\"%s\":{\"left\":%d,\"top\":%d,\"right\":%d,\"bottom\":%d}",
        key, r.left, r.top, r.right, r.bottom);
    j += b;
}

// --- #1046: live ControlRecord / ParamText / focused-TERecord reads -----------------------------
//
// These back the per-item "live" state that supersedes trusting the authored DITL template as
// clickable truth. Every read is guarded (guest_ptr_ok/guest_range_ok); a wild or inconsistent
// read fails CLOSED to an explicit unavailable/suspect state rather than emitting a guess --
// see docs/UI-INTROSPECTION.md "Live item state" for the full contract and liveReason meanings.

// Result of dereferencing a DITL/control-list item's leading ControlHandle to its ControlRecord.
struct ControlLive {
    bool valid = false;      // true iff every field below is trustworthy
    bool suspect = false;    // true iff the failure looks like corruption (vs. a legitimate absence)
    const char *reason = nullptr;   // set iff !valid: "nil-handle" | "wild-handle" | "owner-mismatch"
    int16 top = 0, left = 0, bottom = 0, right = 0;   // contrlRect, LOCAL (pre-origin) coordinates
    bool visible = true;     // contrlVis != 0
    uint8 hilite = 0;        // contrlHilite (255 = dimmed)
    int16 value = 0, min = 0, max = 0;
    std::string title;       // contrlTitle, best-effort (left empty on an unreadable title only)
    bool titleValid = true;  // #1155 F7: false iff the title bytes were unreadable/junk (title left empty
                             // as a FAILED read, not an untitled control) -- callers must fall back to the
                             // authored name rather than silently deleting the item from a find-by-text.
};

struct PopupItemLive {
    std::string label;
    bool enabled = false;
};

// Classic popup CDEF private data is a Handle to {MenuHandle mHandle; SInt16 mID}.  This is
// deliberately not inferred from the control's rectangle or title: only the private record can
// bind the control to the MenuInfo that owns its ordered choices.
struct PopupLive {
    bool present = false;       // contrlData was non-nil, so a popup interpretation was attempted
    bool available = false;     // all structural and semantic cross-checks passed
    const char *reason = nullptr;
    int16 menuID = 0;
    int16 selectedIndex = 0;
    int16 menuWidth = 0;
    int16 menuHeight = 0;
    std::vector<PopupItemLive> items;
};

static bool popup_fail(PopupLive &p, const char *reason) {
    p.reason = reason;
    p.items.clear();            // fail closed: never expose a partially authenticated inventory
    return false;
}

static bool popup_extent_ok(uint32 start, uint32 bytes) {
    return ui_extent_ok(start, bytes);
}

// Decode the standard Classic popup's PopupPrivateData and its MenuInfo.  The last cross-check is
// load-bearing: arbitrary CDEF private data can also begin with pointer-like bytes, and presenting
// such bytes as a popup menu would turn a plausible heap walk into input authority.  Either the
// control shows the selected label as its title, or its range is exactly the menu's items.  Mac OS
// 9.2.2 pop-ups need the second: Finder's Get Info gives them no title, and others a caption.
static bool read_popup_live(uint32 cr, const ControlLive &ctrl, PopupLive &p) {
    p = PopupLive();
    if (!guest_range_ok(cr + kCtrlData + 3)) return false; // ControlRecord already passed, defensive
    uint32 dataH = ui_read_4(cr + kCtrlData);
    if (!dataH) return false;                              // ordinary control: no popup claim
    p.present = true;
    // Arbitrary Appearance CDEF contrlData handles/fields are speculative popup candidates:
    // under VM-on, pointer-like bytes inside [min, RAMSize) can fail guest MMU translation
    // (no-translation). Fail only the popup probe closed so an unmapped CDEF word does not abort
    // the entire window snapshot, while unreadable ControlRecord/window/menu reads still throw.
    try {
        if (!guest_ptr_ok(dataH) || !popup_extent_ok(dataH, 4))
            return popup_fail(p, "wild-data-handle");
        uint32 data = ui_read_4(dataH);
        if (!data) return popup_fail(p, "nil-private-data");
        if (!guest_ptr_ok(data) || !guest_range_ok(data + 5))
            return popup_fail(p, "wild-private-data");

        uint32 menuH = ui_read_4(data + 0);                 // PopupPrivateData.mHandle
        p.menuID = (int16)ui_read_2(data + 4);              // PopupPrivateData.mID
        if (!menuH) return popup_fail(p, "nil-menu-handle");
        if (!guest_ptr_ok(menuH) || !popup_extent_ok(menuH, 4))
            return popup_fail(p, "wild-menu-handle");
        uint32 mi = ui_read_4(menuH);
        if (!mi) return popup_fail(p, "nil-menu-info");
        if (!guest_ptr_ok(mi) || !guest_range_ok(mi + 0x0E))
            return popup_fail(p, "wild-menu-info");

        int16 liveID = (int16)ui_read_2(mi + 0x00);
        if (liveID != p.menuID) return popup_fail(p, "menu-id-mismatch");
        p.menuWidth = (int16)ui_read_2(mi + 0x02);
        p.menuHeight = (int16)ui_read_2(mi + 0x04);
        uint32 enableFlags = ui_read_4(mi + 0x0A);

        uint8 titleLen = ui_read_1(mi + 0x0E);
        if (!guest_range_ok(mi + 0x0E + titleLen))
            return popup_fail(p, "menu-title-extent");
        uint32 item = mi + 0x0F + titleLen;
        const uint32 kMaxMenuBytes = 65536;
        bool terminated = false;
        for (int index = 1; index <= 255; index++) {
            if (item < mi || item - mi >= kMaxMenuBytes || !guest_range_ok(item))
                return popup_fail(p, "menu-item-extent");
            uint8 len = ui_read_1(item);
            if (len == 0) { terminated = true; break; }
            uint32 end = item + 1u + len + 4u;
            if (end <= item || end - mi > kMaxMenuBytes || !guest_range_ok(end - 1))
                return popup_fail(p, "menu-item-extent");
            std::string raw((const char *)ui_read_span(item + 1, len), len);
            PopupItemLive out;
            out.label = macroman_to_utf8(raw);
            out.enabled = index <= 31 ? ((enableFlags & (1u << index)) != 0) : true;
            p.items.push_back(out);
            item = end;
        }
        if (!terminated) return popup_fail(p, "menu-item-limit");

        p.selectedIndex = ctrl.value;                         // GetControlValue: 1-based popup item
        if (p.selectedIndex < 1 || (size_t)p.selectedIndex > p.items.size())
            return popup_fail(p, "selected-index-out-of-range");
        if (!ctrl.titleValid) return popup_fail(p, "selected-title-unavailable");
        if (p.items[(size_t)p.selectedIndex - 1].label != ctrl.title &&
            !(ctrl.min == 1 && (size_t)ctrl.max == p.items.size() && p.items.size() > 1))
            return popup_fail(p, "selected-title-mismatch");
        p.available = true;
        return true;
    } catch (const UIReadRefused &) {
        return popup_fail(p, "unmapped-private-data");
    }
}

static void append_popup(std::string &j, const PopupLive &p) {
    if (!p.present) return;
    j += ",\"popup\":{\"state\":\"";
    j += p.available ? "available\"" : "unavailable\"";
    if (!p.available) {
        j += ",\"reason\":\"";
        j += p.reason ? p.reason : "unavailable";
        j += "\"}";
        return;
    }
    j += ",\"menuID\":" + std::to_string(p.menuID)
       + ",\"selectedIndex\":" + std::to_string(p.selectedIndex)
       + ",\"selectedLabel\":\"" + json_escape(p.items[(size_t)p.selectedIndex - 1].label) + "\""
       + ",\"menuWidth\":" + std::to_string(p.menuWidth)
       + ",\"menuHeight\":" + std::to_string(p.menuHeight) + ",\"items\":[";
    for (size_t i = 0; i < p.items.size(); i++) {
        if (i) j += ",";
        j += "{\"index\":" + std::to_string(i + 1) + ",\"label\":\""
           + json_escape(p.items[i].label) + "\",\"enabled\":"
           + (p.items[i].enabled ? "true" : "false") + "}";
    }
    j += "]}";
}

// Dereference `ch` (a DITL item's leading ControlHandle, or a controlList entry) to its
// ControlRecord and validate it belongs to `ownerWin`. Every deref is bounds-guarded before use.
static bool read_control_live(uint32 ch, uint32 ownerWin, ControlLive &cl, uint32 *cr_out = nullptr) {
    cl = ControlLive();
    if (cr_out) *cr_out = 0;
    if (!ch) { cl.reason = "nil-handle"; return false; }
    if (!guest_ptr_ok(ch) || !ui_extent_ok(ch, 4)) { cl.reason = "wild-handle"; cl.suspect = true; return false; }
    try {
        uint32 cr = ui_read_4(ch);
        if (!cr) { cl.reason = "nil-handle"; return false; }
        // ControlRecord fields through contrlTitle length byte at +0x28 occupy 0x29 bytes.
        if (!guest_ptr_ok(cr) || !ui_extent_ok(cr, kCtrlTitle + 1)) { cl.reason = "wild-handle"; cl.suspect = true; return false; }
        uint32 owner = ui_read_4(cr + kCtrlOwner);
        if (owner != ownerWin) { cl.reason = "owner-mismatch"; cl.suspect = true; return false; }
        int16 t = (int16)ui_read_2(cr + kCtrlRect + 0), l = (int16)ui_read_2(cr + kCtrlRect + 2);
        int16 b = (int16)ui_read_2(cr + kCtrlRect + 4), r = (int16)ui_read_2(cr + kCtrlRect + 6);
        if (!control_rect_sane(t, l, b, r)) { cl.reason = "wild-handle"; cl.suspect = true; return false; }
        cl.top = t; cl.left = l; cl.bottom = b; cl.right = r;
        cl.visible = ui_read_1(cr + kCtrlVis) != 0;
        cl.hilite  = ui_read_1(cr + kCtrlHilite);
        cl.value = (int16)ui_read_2(cr + kCtrlValue);
        cl.min   = (int16)ui_read_2(cr + kCtrlMin);
        cl.max   = (int16)ui_read_2(cr + kCtrlMax);
        uint8 len = ui_read_1(cr + kCtrlTitle);
        if (len > 0) {
            if (cr <= 0xffffffffu - (kCtrlTitle + 1u) && ui_extent_ok(cr + kCtrlTitle + 1u, len)) {
                try {
                    const uint8 *tp = ui_read_span(cr + kCtrlTitle + 1, len);
                    std::string raw; bool ok = true;
                    for (int k = 0; k < (int)len; k++) { uint8 c = tp[k]; if (c < 32) { ok = false; break; } raw.push_back((char)c); }
                    if (ok) cl.title = macroman_to_utf8(raw);
                    else cl.titleValid = false;       // #1155 F7: a control byte in the title = a junk/torn read
                } catch (const UIReadRefused &) {
                    cl.titleValid = false;
                    cl.title.clear();
                }
            } else {
                cl.titleValid = false;            // #1155 F7: the title bytes ran off the end of guest RAM
            }
        }
        if (cr_out) *cr_out = cr;
        cl.valid = true;
        return true;
    } catch (const UIReadRefused &) {
        cl = ControlLive();
        cl.reason = "wild-handle";
        cl.suspect = true;
        return false;
    }
}

// A ParamText resolution attempt for one staticText DITL item's authored '^0'-'^3' bytes.
struct ParamLive {
    bool complete = true;         // false if any placeholder was nil or the result was truncated
    bool unreadable = false;      // true iff a NON-nil DAStrings handle/pointer/length was wild
    std::string text;             // authored text with every readable placeholder substituted
    std::vector<int> params;      // which of ^0.. ^3 were actually resolved (nil is not a failure)
};

enum ParamRead { PR_NIL, PR_OK, PR_BAD };

// Read DAStrings[n] (the live ParamText substitution string for '^n'). PR_NIL is a legitimate,
// common state (that parameter slot is simply unset) and is not itself a failure; PR_BAD means the
// handle/pointer/length looked wild, so the low-mem offset hypothesis (or guest state) is suspect.
static ParamRead read_dastring(int n, std::string &out) {
    uint32 h = ui_read_4(kDAStrings + n * 4);
    if (!h) return PR_NIL;
    if (!guest_ptr_ok(h) || !ui_extent_ok(h, 4)) return PR_BAD;
    try {
        uint32 p = ui_read_4(h);
        if (!p) return PR_NIL;
        if (!guest_ptr_ok(p)) return PR_BAD;
        uint8 len = ui_read_1(p);
        if (!ui_extent_ok(p, 1u + (uint32)len)) return PR_BAD;
        const uint8 *s = ui_read_span(p + 1, len);
        std::string raw;
        for (int i = 0; i < len; i++) {
            uint8 c = s[i];
            if (c < 32 && c != 0x0D) return PR_BAD;    // CR is legitimate alert-text punctuation
            raw.push_back((char)c);
        }
        out = macroman_to_utf8(raw);
        return PR_OK;
    } catch (const UIReadRefused &) {
        return PR_BAD;
    }
}

// Substitute every '^0'-'^3' placeholder present in `authored` from the live DAStrings globals.
// Fails closed (returns false, `unreadable=true`) if ANY needed placeholder's handle/pointer/length
// was wild -- a guess at that point would be indistinguishable from a correct substitution, and the
// #1046 contract is "emit unavailable, never guess" when the offset hypothesis looks wrong.
static bool resolve_paramtext(const std::string &authored, ParamLive &pl) {
    pl = ParamLive();
    std::string text = authored;
    bool anyBad = false;
    for (int n = 0; n < 4; n++) {
        std::string ph = "^" + std::to_string(n);
        if (text.find(ph) == std::string::npos) continue;   // this item doesn't use ^n
        std::string sub;
        ParamRead r = read_dastring(n, sub);
        if (r == PR_BAD) { anyBad = true; continue; }
        if (r == PR_NIL) { pl.complete = false; continue; }  // leave the literal placeholder in place
        size_t at = 0;
        while ((at = text.find(ph, at)) != std::string::npos) { text.replace(at, ph.size(), sub); at += sub.size(); }
        pl.params.push_back(n);
    }
    if (anyBad) { pl.unreadable = true; return false; }
    if (text.size() > 1024) { text.resize(1024); pl.complete = false; }
    pl.text = text;
    return true;
}

static const char *ditl_type_name(int t) {
    switch (t) {
        case 4:  return "button";
        case 5:  return "checkbox";
        case 6:  return "radio";
        case 7:  return "control";
        case 8:  return "staticText";
        case 16: return "editText";
        case 32: return "icon";
        case 64: return "picture";
        default: return "userItem";
    }
}

// Both item walks stop here. A list that stops early, for this or an unreadable record, says so with
// "itemsIncomplete":true, so a consumer does not take the one match it sees for the only one (#343).
static const int kMaxWindowItems = 255;

static void close_items(std::string &j, bool complete) {
    j += complete ? "]" : "],\"itemsIncomplete\":true";
}

// Append the dialog's DITL items (globalized rects) as a JSON array `"items":[...]`. ox,oy = content
// origin (window content-region top-left). defItem = aDefItem. winVisible/screenW/screenH feed the
// `hidden`/`onScreen`/`actionable` computation. All guest reads are bounds-guarded.
//
// #1046: `rect`/`text` are now "best available live value, else authored" -- see
// docs/UI-INTROSPECTION.md "Live item state" for the full field contract (authored/live/*Source/
// liveState/liveReason/hidden/onScreen/actionable). The legacy `value`/`hilite`/`crect` triple is
// retained unchanged for existing consumers; `crect` is a deprecated alias of `live.rect`.
static void serialize_dialog_items(uint32 win, int ox, int oy, int defItem, bool winVisible,
                                    int screenW, int screenH, std::string &j) {
    j += "\"items\":[";
    uint32 ditlH = 0, ditl = 0;
    int count = 0;
    try {
        ditlH = ui_read_4(win + kDlgItems);
        if (!ditlH || !guest_ptr_ok(ditlH) || !ui_extent_ok(ditlH, 4)) { close_items(j, !ditlH); return; }
        ditl = ui_read_4(ditlH);
        if (!ditl || !guest_ptr_ok(ditl) || !ui_extent_ok(ditl, 2)) { close_items(j, false); return; }
        count = (int16)ui_read_2(ditl) + 1;            // stored as N-1
    } catch (const UIReadRefused &) {
        close_items(j, false);
        return;
    }
    if (count < 0 || count > kMaxWindowItems) { close_items(j, false); return; }
    uint32 p = ditl + 2;
    int i = 0;
    for (; i < count; i++) {
        int16 top = 0, left = 0, bot = 0, right = 0;
        uint8 typeByte = 0, dlen = 0;
        bool authoredEnabled = false;
        int type = 0;
        std::string authoredText;
        bool isTextItem = false;
        bool isCtrl = false;
        uint32 controlHandle = 0;
        try {
            if (!ui_extent_ok(p, 14)) break;                 // 14-byte item header must be in RAM
            top  = (int16)ui_read_2(p + 4);  left  = (int16)ui_read_2(p + 6);
            bot  = (int16)ui_read_2(p + 8);  right = (int16)ui_read_2(p + 10);
            typeByte = ui_read_1(p + 12);
            authoredEnabled = (typeByte & 0x80) == 0;
            type = typeByte & 0x7F;
            dlen = ui_read_1(p + 13);
            isTextItem = (type == 4 || type == 5 || type == 6 || type == 8 || type == 16);
            if (isTextItem && dlen > 0 && p <= 0xffffffffu - 14u && ui_extent_ok(p + 14u, dlen)) {
                const uint8 *d = ui_read_span(p + 14, dlen);
                std::string raw; bool ok = true;
                for (int k = 0; k < dlen; k++) { uint8 c = d[k]; if (c < 32) { ok = false; break; } raw.push_back((char)c); }
                if (ok) authoredText = macroman_to_utf8(raw);
            }
            isCtrl = (type == 4 || type == 5 || type == 6 || type == 7);
            if (isCtrl) {
                controlHandle = ui_read_4(p);              // ControlHandle (item leading field)
            }
        } catch (const UIReadRefused &) {
            break;
        }
        bool hasParams = isTextItem &&
            (authoredText.find("^0") != std::string::npos || authoredText.find("^1") != std::string::npos ||
             authoredText.find("^2") != std::string::npos || authoredText.find("^3") != std::string::npos);

        // --- live resolution: exactly one applicable source per item type ---
        bool live = false;
        const char *liveSource = nullptr;      // "ControlRecord" | "ParamText" | "TERecord"
        bool suspect = false;
        const char *liveReason = "type-has-no-live-source";   // icon/picture/userItem default
        ControlLive ctrl;
        PopupLive popup;
        ParamLive param;
        std::string editText; int editLen = 0; bool editComplete = true;
        // #1155 F1: ParamText resolves from the DAStrings ($0AA0) GLOBAL, not a per-window record, so a
        // background dialog reports today's strings rather than the pixels drawn under an EARLIER
        // ParamText call. It is a real live read but not window-scoped -- labelled `global`, never
        // unqualified `live`, so a consumer can weigh the caveat.
        bool paramTextGlobal = false;

        if (isCtrl) {
            uint32 ctrlRec = 0;
            if (read_control_live(controlHandle, win, ctrl, &ctrlRec)) {
                live = true; liveSource = "ControlRecord";
                read_popup_live(ctrlRec, ctrl, popup);
            }
            else { suspect = ctrl.suspect; liveReason = ctrl.reason; }
        } else if (type == 8) {
            if (hasParams) {
                if (resolve_paramtext(authoredText, param)) {
                    live = true; liveSource = "ParamText(global)"; paramTextGlobal = true;
                    liveReason = "paramtext-global-not-window-scoped";
                } else liveReason = "paramtext-unreadable";
            } else {
                liveReason = "no-length-source";
            }
        } else if (type == 16) {
            try {
                if (win > 0xffffffffu - kDlgEditField || !ui_extent_ok(win + kDlgEditField, 2)) {
                    liveReason = "no-length-source";           // can't even tell what's focused
                } else if ((int16)ui_read_2(win + kDlgEditField) != i) {
                    liveReason = "not-focused";                // a DIFFERENT item is confirmed focused
                } else {
                    uint32 textH = (win <= 0xffffffffu - kDlgTextH && ui_extent_ok(win + kDlgTextH, 4))
                                 ? ui_read_4(win + kDlgTextH) : 0;
                    uint32 te = (textH && guest_ptr_ok(textH) && ui_extent_ok(textH, 4)) ? ui_read_4(textH) : 0;
                    if (te && guest_ptr_ok(te) && ui_extent_ok(te, kTERecHText + 4)) {
                        int16 teLen = (int16)ui_read_2(te + kTERecLength);
                        uint32 hText = ui_read_4(te + kTERecHText);
                        int cap = (teLen > 1024) ? 1024 : teLen;
                        uint32 tp = (teLen >= 0 && hText && guest_ptr_ok(hText) && ui_extent_ok(hText, 4)) ? ui_read_4(hText) : 0;
                        if (teLen >= 0 && tp && (cap == 0 || ui_extent_ok(tp, (uint32)cap))) {
                            const uint8 *s = ui_read_span(tp, cap);
                            std::string raw; bool ok = true;
                            for (int k = 0; k < cap; k++) {
                                uint8 c = s[k];
                                if (c < 32 && c != 0x0D) { ok = false; break; }   // CR is legitimate line text
                                raw.push_back((char)c);
                            }
                            if (ok) {
                                editText = macroman_to_utf8(raw); editLen = teLen; live = true; liveSource = "TERecord";
                                editComplete = (teLen <= 1024);   // #1155 F6: teLen>1024 was silently truncated
                            }
                        }
                    }
                    if (!live) liveReason = "no-length-source";
                }
            } catch (const UIReadRefused &) {
                live = false;
                liveReason = "no-length-source";
            }
        }
        // #1155 F1: ParamText is its own `global` state -- a live read whose scope the consumer must weigh.
        const char *liveState = paramTextGlobal ? "global"
                              : (live ? "live" : (suspect ? "suspect" : "unavailable"));

        // --- final rect/text: best available live value, else the authored DITL template ---
        int fTop, fLeft, fBottom, fRight; const char *rectSource; int16 localLeft;
        if (isCtrl && live) {
            fTop = ctrl.top + oy; fLeft = ctrl.left + ox; fBottom = ctrl.bottom + oy; fRight = ctrl.right + ox;
            rectSource = "ControlRecord"; localLeft = ctrl.left;
        } else {
            fTop = top + oy; fLeft = left + ox; fBottom = bot + oy; fRight = right + ox;
            rectSource = "DITL"; localLeft = left;
        }
        std::string finalText; const char *textSource = nullptr; bool haveText = false;
        // A resource-control DITL item (type 7) stores a resource ID in its authored bytes, but its
        // instantiated ControlRecord still owns the current title. Reading that bounded live title
        // preserves #1149's VM-panel controls without presenting the resource ID as text.
        if (isCtrl && live && ctrl.titleValid) {
            finalText = ctrl.title; textSource = "ControlRecord"; haveText = true;
        } else if (type == 8 && live) {
            finalText = param.text; textSource = "ParamText(global)"; haveText = true;   // #1155 F1
        } else if (type == 16 && live) {
            finalText = editText; textSource = "TERecord"; haveText = true;
        } else if (isTextItem) {
            finalText = authoredText; textSource = "DITL"; haveText = true;
        }

        bool hidden = (localLeft >= 16384) || (isCtrl && live && !ctrl.visible);
        bool onScreen = (fRight > fLeft && fBottom > fTop)
                      && !(fLeft >= screenW || fRight <= 0 || fTop >= screenH || fBottom <= 0);
        bool actionable = isCtrl && live && !hidden && onScreen
                        && ctrl.hilite != 255 && authoredEnabled && winVisible;

        if (i) j += ",";
        const char *serializedType = popup.available ? "popupMenu" : ditl_type_name(type);
        j += "{\"index\":" + std::to_string(i + 1) + ",\"type\":\"" + serializedType + "\","
           + "\"rect\":{\"left\":" + std::to_string(fLeft) + ",\"top\":" + std::to_string(fTop)
           + ",\"right\":" + std::to_string(fRight) + ",\"bottom\":" + std::to_string(fBottom) + "},"
           + "\"enabled\":" + (authoredEnabled ? "true" : "false");
        if (i + 1 == defItem) j += ",\"default\":true";
        if (haveText) { j += ",\"text\":\""; j += json_escape(finalText); j += "\""; }
        if (isCtrl && live) {
            // Legacy compatibility triple, UNCHANGED shape; crect is a deprecated alias of live.rect.
            j += ",\"value\":" + std::to_string(ctrl.value) + ",\"hilite\":" + std::to_string((int)ctrl.hilite)
               + ",\"crect\":{\"left\":" + std::to_string(fLeft) + ",\"top\":" + std::to_string(fTop)
               + ",\"right\":" + std::to_string(fRight) + ",\"bottom\":" + std::to_string(fBottom) + "}";
        }
        append_popup(j, popup);
        if (hasParams) j += ",\"hasParams\":true";

        // --- #1046 additions (appended only -- never inserted between the legacy fields above) ---
        j += ",\"authored\":{\"rect\":{\"left\":" + std::to_string(left + ox) + ",\"top\":" + std::to_string(top + oy)
           + ",\"right\":" + std::to_string(right + ox) + ",\"bottom\":" + std::to_string(bot + oy) + "},"
           + "\"enabled\":" + (authoredEnabled ? "true" : "false");
        if (isTextItem) { j += ",\"text\":\""; j += json_escape(authoredText); j += "\""; }
        j += "}";
        j += std::string(",\"rectSource\":\"") + rectSource + "\"";
        if (textSource) j += std::string(",\"textSource\":\"") + textSource + "\"";
        j += std::string(",\"liveState\":\"") + liveState + "\"";
        // #1155 F1: `global` carries a liveReason too (its caveat), so emit whenever a reason is set.
        if (!live || paramTextGlobal) j += std::string(",\"liveReason\":\"") + liveReason + "\"";
        if (live) {
            j += ",\"live\":{";
            if (liveSource == std::string("ControlRecord")) {
                j += "\"source\":\"ControlRecord\",\"rect\":{\"left\":" + std::to_string(fLeft) + ",\"top\":" + std::to_string(fTop)
                   + ",\"right\":" + std::to_string(fRight) + ",\"bottom\":" + std::to_string(fBottom) + "},"
                   + "\"visible\":" + (ctrl.visible ? "true" : "false") + ",\"hilite\":" + std::to_string((int)ctrl.hilite)
                   + ",\"value\":" + std::to_string(ctrl.value) + ",\"min\":" + std::to_string(ctrl.min)
                   + ",\"max\":" + std::to_string(ctrl.max) + ",\"title\":\"" + json_escape(ctrl.title) + "\"";
                // #1155 F7: disclose a FAILED title read (empty title != untitled control). Emitted only
                // when false -- a dialog item always has the authored name to fall back to, so a valid
                // live title needs no disclosure (the control-list path, which has no authored fallback,
                // always discloses titleValid instead).
                if (!ctrl.titleValid) j += ",\"titleValid\":false";
            } else if (liveSource == std::string("ParamText(global)")) {
                j += "\"source\":\"ParamText(global)\",\"text\":\"" + json_escape(param.text) + "\",\"params\":[";
                for (size_t k = 0; k < param.params.size(); k++) { if (k) j += ","; j += std::to_string(param.params[k]); }
                j += std::string("],\"complete\":") + (param.complete ? "true" : "false");
            } else if (liveSource == std::string("TERecord")) {
                j += "\"source\":\"TERecord\",\"text\":\"" + json_escape(editText) + "\",\"focused\":true,\"length\":"
                   + std::to_string(editLen) + ",\"complete\":" + (editComplete ? "true" : "false");   // #1155 F6
            }
            j += "}";
        }
        j += std::string(",\"hidden\":") + (hidden ? "true" : "false");
        j += std::string(",\"onScreen\":") + (onScreen ? "true" : "false");
        // #1155: `actionable` is TRI-STATE. It is a CONTROL-clickability claim and requires a confident
        // live ControlRecord read; for every other item (non-control types, or a failed/suspect control
        // read) it is `null` = "not determined", and a consumer must fall back to its pre-#1046 behaviour
        // rather than read `false` as a positive "do not click".
        if (isCtrl && live) j += std::string(",\"actionable\":") + (actionable ? "true" : "false");
        else                j += ",\"actionable\":null";
        j += "}";

        uint32 adv = 14u + dlen + (dlen & 1);              // 14-byte header is even; pad dlen to even
        if (p > 0xffffffffu - adv) { i++; break; }          // this item was emitted
        p += adv;
    }
    close_items(j, i == count);
}

// Walk WindowRecord.controlList -> ControlRecord chain (non-dialog windows) and emit an "items":[...]
// JSON array so find_item/click_item can address controls by name on any window kind.
//
// Source: classic Mac Toolbox Inside Macintosh Vol I, Chapter 7 (Control Manager).
// Technique: walk the singly-linked ControlHandle chain at WindowRecord+0x8C (controlList), deref each
// ControlHandle via the shared read_control_live() helper (also used by serialize_dialog_items) --
// same ControlRecord layout, same owner/rect/visibility guards. Non-dialog windows previously had no
// items array at all, so the installer's Continue/Install buttons (which live in a movable-modal/
// document window, NOT a dialogKind=2 window) were invisible to find_item/click_item.
//
// #1046: there is no DITL template here, so every item is uniformly live-or-absent -- `authored` is
// never emitted; `hidden`/`onScreen`/`actionable` use the same rules as the dialog-item path.
static void serialize_window_controls(uint32 win, int ox, int oy, bool winVisible,
                                      int screenW, int screenH, std::string &j) {
    j += "\"items\":[";
    uint32 head = ui_read_4(win + kWinControlList);   // ControlHandle (head of chain; 0 = none)

    int emitted = 0;
    uint32 ch = head;
    for (int guard = 0; guard < kMaxWindowItems && ch && guest_ptr_ok(ch) && ui_extent_ok(ch, 4); guard++) {
        uint32 crPeek = 0, next = 0;
        try {
            crPeek = ui_read_4(ch);
            if (!crPeek || !guest_ptr_ok(crPeek) || !ui_extent_ok(crPeek, 0x2B)) {
                break;  // wild deref — stop walk entirely (chain may be corrupt)
            }
            next = ui_read_4(crPeek + 0x00);       // nextControl — read before any skip below
        } catch (const UIReadRefused &) {
            break;
        }

        ControlLive ctrl;
        if (!read_control_live(ch, win, ctrl)) {
            // A degenerate/wild rect or an owner mismatch means this slot is not a trustworthy
            // control — skip it (protects the driver from a garbage read) and keep walking the
            // chain, exactly as the pre-#1046 degenerate-rect guard did.
            ch = next;
            continue;
        }
        PopupLive popup;
        read_popup_live(crPeek, ctrl, popup);

        // type: "button" when title is non-empty (makes _find_button / find_item match by text),
        // "control" otherwise (anonymous control, e.g. scroll bar or custom widget).
        const char *ctype = popup.available ? "popupMenu" : (ctrl.title.empty() ? "control" : "button");
        bool enabled = (ctrl.hilite != 255);
        int fLeft = ctrl.left + ox, fTop = ctrl.top + oy, fRight = ctrl.right + ox, fBottom = ctrl.bottom + oy;
        bool hidden = (ctrl.left >= 16384) || !ctrl.visible;
        bool onScreen = (fRight > fLeft && fBottom > fTop)
                      && !(fLeft >= screenW || fRight <= 0 || fTop >= screenH || fBottom <= 0);
        bool actionable = !hidden && onScreen && enabled && winVisible;

        if (emitted++) j += ",";
        j += "{\"index\":" + std::to_string(emitted) + ",\"type\":\"" + ctype + "\","
           + "\"rect\":{\"left\":" + std::to_string(fLeft) + ",\"top\":" + std::to_string(fTop)
           + ",\"right\":" + std::to_string(fRight) + ",\"bottom\":" + std::to_string(fBottom) + "},"
           + "\"enabled\":" + (enabled ? "true" : "false") + ",\"value\":" + std::to_string(ctrl.value)
           + ",\"hilite\":" + std::to_string((int)ctrl.hilite);
        if (!ctrl.title.empty()) { j += ",\"text\":\""; j += json_escape(ctrl.title); j += "\""; }
        append_popup(j, popup);
        j += ",\"rectSource\":\"ControlRecord\",\"liveState\":\"live\",\"live\":{"
             "\"source\":\"ControlRecord\",\"rect\":{\"left\":" + std::to_string(fLeft) + ",\"top\":" + std::to_string(fTop)
           + ",\"right\":" + std::to_string(fRight) + ",\"bottom\":" + std::to_string(fBottom) + "},"
           + "\"visible\":" + (ctrl.visible ? "true" : "false") + ",\"hilite\":" + std::to_string((int)ctrl.hilite)
           + ",\"value\":" + std::to_string(ctrl.value) + ",\"min\":" + std::to_string(ctrl.min)
           + ",\"max\":" + std::to_string(ctrl.max) + ",\"title\":\"" + json_escape(ctrl.title) + "\""
           // #1155 F7: the control-list path has NO authored DITL to fall back to, so it always
           // discloses whether the live title read succeeded (empty+titleValid:false = a failed read).
           + ",\"titleValid\":" + (ctrl.titleValid ? "true" : "false") + "}"
           + ",\"hidden\":" + (hidden ? "true" : "false") + ",\"onScreen\":" + (onScreen ? "true" : "false")
           + ",\"actionable\":" + (actionable ? "true" : "false");
        j += "}";

        ch = next;
    }
    close_items(j, ch == 0);                       // the chain ends in a nil handle
}

struct ParsedMenuItem {
    int index;
    bool enabled;
    std::string text;
    uint8 iconOrScript;
    uint8 cmdChar;
    uint8 markChar;
    uint8 style;
};

struct ParsedMenu {
    int16 id;
    int16 width;
    int16 height;
    bool enabled;
    bool isApple;
    std::string title;
    std::vector<ParsedMenuItem> items;
};

// Parse one MenuHandle -> MenuInfo with full extent and terminator validation before
// emitting any JSON, so dangling handles or corrupt lengths fail closed cleanly.
static bool read_menu_info(uint32 mh, ParsedMenu &out) {
    if (!mh || !guest_ptr_ok(mh) || !ui_extent_ok(mh, 4)) return false;
    try {
        uint32 mi = ui_read_4(mh);
        if (!mi || !guest_ptr_ok(mi) || !ui_extent_ok(mi, 0x0F)) return false;
        out.id = (int16)ui_read_2(mi);
        out.width = (int16)ui_read_2(mi + 0x02);
        out.height = (int16)ui_read_2(mi + 0x04);
        uint32 enableFlags = ui_read_4(mi + 0x0A);
        out.enabled = (enableFlags & 1u) != 0;
        uint8 titleLen = ui_read_1(mi + 0x0E);
        if (titleLen > 63 || !ui_extent_ok(mi + 0x0E, 1u + titleLen)) return false;
        const uint8 *tp = ui_read_span(mi + 0x0E, 1u + titleLen);
        out.isApple = (titleLen == 1 && tp[1] == 0x14);
        if (out.isApple) {
            out.title = "\xef\xa3\xbf"; /* U+F8FF */
        } else {
            std::string raw((const char *)tp + 1, titleLen);
            out.title = macroman_to_utf8(raw);
        }
        out.items.clear();
        uint32 p = mi + 0x0F + titleLen;
        const uint32 kMaxMenuBytes = 65536;
        bool terminated = false;
        for (int k = 1; k <= 255; k++) {
            if (p < mi || p - mi >= kMaxMenuBytes || !guest_range_ok(p)) return false;
            uint8 ilen = ui_read_1(p);
            if (ilen == 0) { terminated = true; break; }
            if (ilen > 63) return false;
            uint32 end = p + 1u + ilen + 4u;
            if (end <= p || end - mi > kMaxMenuBytes || !guest_range_ok(end - 1)) return false;
            const uint8 *ip = ui_read_span(p + 1, ilen);
            const uint8 *tr = ui_read_span(p + 1 + ilen, 4);
            ParsedMenuItem item;
            item.index = k;
            item.enabled = (k <= 31) ? ((enableFlags & (1u << k)) != 0) : true;
            item.text = macroman_to_utf8(std::string((const char *)ip, ilen));
            item.iconOrScript = tr[0];
            item.cmdChar = tr[1];
            item.markChar = tr[2];
            item.style = tr[3];
            out.items.push_back(std::move(item));
            p = end;
        }
        return terminated;
    } catch (const UIReadRefused &) {
        return false;
    }
}

static void append_menu_items_json(std::string &j, const ParsedMenu &m) {
    for (size_t idx = 0; idx < m.items.size(); idx++) {
        const ParsedMenuItem &item = m.items[idx];
        if (idx > 0) j += ",";
        char ib[96];
        snprintf(ib, sizeof(ib), "{\"index\":%d,\"enabled\":%s,\"text\":\"",
                 item.index, item.enabled ? "true" : "false");
        j += ib; j += json_escape(item.text); j += "\"";
        if (item.cmdChar > 0x20) {
            std::string keyUtf8 = macroman_to_utf8(std::string(1, (char)item.cmdChar));
            j += ",\"cmdKey\":\""; j += json_escape(keyUtf8); j += "\"";
        } else if (item.cmdChar == 0x1B) {
            char sc[32];
            snprintf(sc, sizeof(sc), ",\"submenu\":%d", (int)item.markChar);
            j += sc;
        }
        char tb[96];
        // Per MENUBAR-READ-SPEC.md, cmdChar 0x1B encodes submenu ID in markChar and
        // 0x1C..0x1E repurpose markChar for icon/script codes, not a check mark.
        if (item.cmdChar < 0x1B || item.cmdChar > 0x1E) {
            snprintf(tb, sizeof(tb), ",\"iconOrScript\":%u,\"markChar\":%u,\"style\":%u}",
                     (unsigned)item.iconOrScript, (unsigned)item.markChar, (unsigned)item.style);
        } else {
            snprintf(tb, sizeof(tb), ",\"iconOrScript\":%u,\"style\":%u}",
                     (unsigned)item.iconOrScript, (unsigned)item.style);
        }
        j += tb;
    }
}

// Walk the live menu bar (MenuList $0A1C) and append a "menuBar" JSON object. Read-only; every deref
// guarded. Handle-anchoring: a menu whose MenuInfo/title looks wild stops the walk (a wrong stride
// surfaces as a bad deref, not garbage output).
static void serialize_menu_bar(std::string &j) {
    uint16 mbarHeight = ui_read_2(0x0BAA);
    j += "\"menuBar\":{";
    char hb[64];
    snprintf(hb, sizeof(hb), "\"height\":%u,", mbarHeight);
    j += hb;
    uint32 listH = ui_read_4(0x0A1C);
    if (!listH || !guest_ptr_ok(listH) || !popup_extent_ok(listH, 4)) {
        j += "\"menus\":[],\"submenus\":[]}";
        return;
    }
    uint32 lp = ui_read_4(listH);
    if (!lp || !guest_ptr_ok(lp) || !popup_extent_ok(lp, 6)) {
        j += "\"menus\":[],\"submenus\":[]}";
        return;
    }
    uint16 lastMenu = ui_read_2(lp);                 // = numMenus * 6
    int16 lastRight = (int16)ui_read_2(lp + 2);
    snprintf(hb, sizeof(hb), "\"lastRight\":%d,\"menus\":[", lastRight);
    j += hb;
    if (lastMenu == 0 || (lastMenu % 6) != 0) {
        j += "],\"submenus\":[]}";
        return;
    }
    int numMenus = lastMenu / 6;
    if (numMenus > 64) {
        j += "],\"submenus\":[]}";
        return;
    }

    struct BarMenuSlot { uint32 mh; int16 menuLeft; };
    std::vector<BarMenuSlot> slots;
    slots.reserve((size_t)numMenus);
    for (int i = 0; i < numMenus; i++) {
        uint32 entry = lp + 6u + (uint32)i * 6u;
        if (entry < lp || !popup_extent_ok(entry, 6)) break;
        BarMenuSlot s;
        s.mh = ui_read_4(entry);
        s.menuLeft = (int16)ui_read_2(entry + 4);
        slots.push_back(s);
    }

    int emitted = 0;
    for (size_t i = 0; i < slots.size(); i++) {
        if (!slots[i].mh) continue;                  // MENUBAR-READ-SPEC.md:68 skip nil slot
        ParsedMenu m;
        if (!read_menu_info(slots[i].mh, m)) break;  // handle-anchoring: bad non-nil -> stop
        int16 menuTitleRight = (i + 1 < slots.size()) ? slots[i + 1].menuLeft : lastRight;
        if (emitted++) j += ",";
        char mb[192];
        snprintf(mb, sizeof(mb),
                 "{\"id\":%d,\"menuLeft\":%d,\"menuWidth\":%d,\"menuHeight\":%d,"
                 "\"menuTitleRight\":%d,\"enabled\":%s%s,\"title\":\"",
                 m.id, slots[i].menuLeft, m.width, m.height, menuTitleRight,
                 m.enabled ? "true" : "false", m.isApple ? ",\"role\":\"apple\"" : "");
        j += mb; j += json_escape(m.title); j += "\",\"items\":[";
        append_menu_items_json(j, m);
        j += "]}";
    }
    j += "],\"submenus\":[";

    // Hierarchical menus inserted via InsertMenu(m, -1) live after the bar entries:
    // HMenuBarHeader (6B: uint16 lastHMenu, uint32 menuTitleBits) followed by HMenuBarMenu[i] (6B).
    // Compute the MenuList handle's logical Memory Manager block size from its 12-byte header
    // ([lp-12] flags_word, [lp-8] size_word) so adjacent heap bytes past MenuList are never read
    // as an HMenuBarHeader when no hierarchical menus are present.
    uint32 menuListLogicalSize = 0;
    if (lp >= 12u && ui_extent_ok(lp - 12u, 8)) {
        try {
            const uint32 flags_word = ui_read_4(lp - 12u);
            const uint32 size_word = ui_read_4(lp - 8u);
            const uint32 declared = size_word & 0xffffffu;
            const uint32 correction = flags_word & 0xffu;
            if (declared >= 12u + correction) {
                menuListLogicalSize = declared - 12u - correction;
            }
        } catch (const UIReadRefused &) {
            menuListLogicalSize = 0;
        }
    }

    const uint32 hHdrOff = 6u + (uint32)lastMenu;
    if (hHdrOff <= menuListLogicalSize && menuListLogicalSize - hHdrOff >= 6u &&
        lp <= 0xffffffffu - hHdrOff) {
        uint32 hHdr = lp + hHdrOff;
        if (ui_extent_ok(hHdr, 6)) {
            try {
                uint16 lastHMenu = ui_read_2(hHdr);
                if (lastHMenu > 0 && (lastHMenu % 6) == 0) {
                    int numSubmenus = lastHMenu / 6;
                    if (numSubmenus <= 128) {
                        int subEmitted = 0;
                        for (int hi = 0; hi < numSubmenus; hi++) {
                            const uint32 hEntryOff = hHdrOff + 6u + (uint32)hi * 6u;
                            if (hEntryOff > menuListLogicalSize || menuListLogicalSize - hEntryOff < 6u ||
                                lp > 0xffffffffu - hEntryOff) {
                                break;
                            }
                            uint32 hEntry = lp + hEntryOff;
                            if (!ui_extent_ok(hEntry, 6)) break;
                            uint32 subMh = ui_read_4(hEntry);
                            if (!subMh) continue;
                            ParsedMenu sm;
                            if (!read_menu_info(subMh, sm)) break;
                            if (subEmitted++) j += ",";
                            char sb[160];
                            snprintf(sb, sizeof(sb),
                                     "{\"id\":%d,\"menuWidth\":%d,\"menuHeight\":%d,"
                                     "\"enabled\":%s%s,\"title\":\"",
                                     sm.id, sm.width, sm.height,
                                     sm.enabled ? "true" : "false",
                                     sm.isApple ? ",\"role\":\"apple\"" : "");
                            j += sb; j += json_escape(sm.title); j += "\",\"items\":[";
                            append_menu_items_json(j, sm);
                            j += "]}";
                        }
                    }
                }
            } catch (const UIReadRefused &) {
                // Keep menus already serialized; stop submenu walk cleanly.
            }
        }
    }
    j += "]}";
}

// Serialize the window list (Backend A) to JSON. nonce is the request nonce echoed into output.
static std::string serialize_snapshot_raw(const std::string &nonce) {
    std::string j = "{";
    char hdr[256];

    // header
    uint32 ticks = ui_read_4(kTicks);
    uint16 sv = ui_read_2(kSysVersion);
    int sv_maj = (sv >> 8) & 0xf, sv_min = (sv >> 4) & 0xf, sv_bug = sv & 0xf;
    snprintf(hdr, sizeof(hdr),
        "\"schemaVersion\":1,\"backend\":\"A\",\"nonce\":\"%s\",\"ticks\":%u,"
        "\"sysVersion\":\"%d.%d.%d\",\"coords\":\"global\",\"text\":\"utf-8\",",
        json_escape(nonce).c_str(), ticks, sv_maj, sv_min, sv_bug);
    j += hdr;

    // This is a point-in-time guest low-memory read in the same request as the UI walk.
    // It does not observe writes: an error that was set and cleared between requests is
    // invisible, and a single value cannot identify the producer of an alert. Fail closed
    // when this guest RAM view does not cover both bytes instead of inventing a clean code.
    j += "\"dserrCode\":{\"address\":\"0x00000af0\",\"source\":\"typed guest READ2\","
         "\"view\":\"guest-low-memory\",";
    if (guest_ptr_ok(kDSErrCode) && guest_range_ok(kDSErrCode + 1)) {
        char sample[64];
        snprintf(sample, sizeof(sample), "\"status\":\"readable\",\"valueHex\":\"%04x\"},",
                 (unsigned)ui_read_2(kDSErrCode));
        j += sample;
    } else {
        j += "\"status\":\"unavailable\",\"valueHex\":null},";
    }

    // #2681: fresh 9.2.2 guests show a black highlight colour. HiliteRGB is the standard Mac
    // low-memory global at $0DA0 (RGBColor, three big-endian 16-bit components). The QEMU
    // mac99 oracle reads `00000da0: cccccccc ffffffff` there (dumps/hilite-black-20261027/
    // qemu-hilite-reads.txt), i.e. factory lavender cccc/cccc/ffff, so a test can compare our
    // guest against that value at each step without a screenshot. This is a passive, copied,
    // read-only sample like dserrCode: it never writes the cell, and it says nothing about who
    // wrote the value or when (NVRAM restore, a control panel, or nothing at all). Fail closed
    // as `unavailable` rather than report zeros (which would read as "black") when the RAM
    // view does not cover all six bytes.
    j += "\"hiliteRGB\":{\"address\":\"0x00000da0\",\"source\":\"copied guest READ6\","
         "\"view\":\"guest-low-memory\",";
    if (guest_ptr_ok(kHiliteRGB) && guest_range_ok(kHiliteRGB + 5)) {
        const uint8 *c = ui_read_span(kHiliteRGB, 6);
        char sample[80];
        snprintf(sample, sizeof(sample), "\"status\":\"readable\",\"valueHex\":\"%02x%02x%02x%02x%02x%02x\"},",
                 c[0], c[1], c[2], c[3], c[4], c[5]);
        j += sample;
    } else {
        j += "\"status\":\"unavailable\",\"valueHex\":null},";
    }

    const char *wire = getenv("NS_NVRAM_NATIVE_WIRE");
    const char *service_witness = getenv("NS_NVRAM_SERVICE_WITNESS");
    if ((wire && !strcmp(wire, "1")) ||
        (service_witness && !strcmp(service_witness, "1"))) {
        // v02.28 ROM50007788..7790 reads ExpandMem[$02b6]+$02fc. Sample at
        // request time so an early capped DR probe cannot hide later install.
        // The explicit passive witness also samples wire-OFF: omission cannot
        // certify a null service. It never enables the device or writes guest
        // state. A pointer alone proves neither callback success nor lifetime.
        uint32 expand = 0, service = 0; bool readable = false;
        try {
            expand = ui_read_4(0x02b6);
            if (expand && expand <= UINT32_MAX - 0x02ff) {
                service = ui_read_4(expand + 0x02fc); readable = true;
            }
        } catch (const UIReadRefused &) { } // Keep UI evidence; fail only this sample closed.
        j += "\"nvramService\":{\"source\":\"typed guest READ4 via [$02b6]+$02fc\","
             "\"view\":\"guest-logical-memory\",";
        if (readable) {
            char sample[160];
            snprintf(sample, sizeof(sample), "\"status\":\"readable\",\"expandMemHex\":\"%08x\",\"address\":\"0x%08x\",\"valueHex\":\"%08x\"},",
                     expand, expand + 0x02fc, service);
            j += sample;
        } else j += "\"status\":\"unavailable\",\"valueHex\":null},";
    }

    // screen from CrsrPin (Rect) + real depth from main GDevice.
    int screenW = 0, screenH = 0;
    {
        int16 t = (int16)ui_read_2(kCrsrPin + 0), l = (int16)ui_read_2(kCrsrPin + 2);
        int16 b = (int16)ui_read_2(kCrsrPin + 4), rt = (int16)ui_read_2(kCrsrPin + 6);
        screenW = rt - l;
        screenH = b - t;
        int depth = read_screen_depth();
        char sc[96];
        snprintf(sc, sizeof(sc), "\"screen\":{\"width\":%d,\"height\":%d,\"depth\":%d},", screenW, screenH, depth);
        j += sc;
    }
    serialize_menu_bar(j);
    j += ",";

    // Walk the window list, building per-window JSON into windows_json.
    // modalActive and frontWindowIndex are determined during the walk.
    uint32 front = ui_read_4(kWindowList);
    std::string windows_json;
    int idx = 0, front_index = -1;
    bool front_is_modal = false;
    // #1045: the mechanical fact ([APP]'s own "modal" check -- windowKind==2, nothing else) kept
    // separate from front_is_modal's WDEF-variant INFERENCE below. A dialog whose variant does not
    // decode to "modal" still leaves this true, which is exactly the Setup Assistant quit-alert
    // case (#1028): [APP] reported modal=1 (dialogKind) for the same window this walk reports
    // modality:"modeless" for, because the two signals measure different things.
    //
    // This must read the RAW list head (`front`), not the first visible window: [APP]'s own check
    // (emul_op.cpp) reads WindowList head unconditionally, with no visibility filter. Reusing the
    // walk's visibility-filtered front_index here would silently reintroduce the exact
    // two-signals-disagree confusion this field exists to eliminate, whenever the head window is
    // hidden-but-linked (see "Fix 1" below).
    bool front_is_dialog_record = false;
    bool front_dialog_record_measured = (front != 0 && guest_ptr_ok(front) && ui_extent_ok(front, 0xA0));
    if (front_dialog_record_measured)
        front_is_dialog_record = ((int16)ui_read_2(front + kWinKind) == 2);

    for (uint32 win = front; win && guest_ptr_ok(win); win = ui_read_4(win + kWinNext)) {
        if (!ui_extent_ok(win, 0xA0)) break;   // ensure the whole WindowRecord is in RAM before reading its fields

        int16 kind = (int16)ui_read_2(win + kWinKind);
        bool isDialog = (kind == 2);
        bool visible  = ui_read_1(win + kWinVisible) != 0;   // byte read
        bool active   = ui_read_1(win + kWinHilited) != 0;

        // title — must come before suspect computation
        bool tvalid;
        std::string title = window_title(win, &tvalid);

        // modality: from the window VARIANT (high byte of windowDefProc @+0x7E via GetWVariant),
        // gated to dialog windows ONLY. For non-dialog windows always "none". This is an INFERENCE,
        // not a measurement -- non-standard WDEFs and third-party DAs can report a variant this
        // 1/3/5 mapping gets wrong (see UI-INTROSPECTION.md 8.2). `wdefVariant` below carries the
        // raw byte the inference was made from, so a consumer can tell source from label.
        const char *modality = "none";
        int wdefVariant = -1;              // -1 = not applicable (non-dialog window)
        if (isDialog) {
            wdefVariant = ui_read_1(win + kWinDefProc);   // high byte of windowDefProc = GetWVariant code
            if (wdefVariant == 1 || wdefVariant == 3)      modality = "modal";
            else if (wdefVariant == 5)                     modality = "movableModal";
            else                                           modality = "modeless";
        }

        // Fix 1: front_index = first VISIBLE window (list head can be hidden-but-linked).
        // front_is_dialog_record is NOT set here -- it's the raw-head fact computed above,
        // independent of visibility, to match [APP]'s own unconditional check (see above).
        if (front_index < 0 && visible) {
            front_index = idx;
            front_is_modal = (strcmp(modality, "modal") == 0);
        }

        Rect16 sb = region_bbox(ui_read_4(win + kWinStruc));
        Rect16 cb = region_bbox(ui_read_4(win + kWinCont));
        bool suspect = !sb.ok || !cb.ok || !tvalid;

        // Geometry-based desktop detection: a non-dialog window whose bounds span essentially the
        // full screen (within a small tolerance). The Finder desktop window always occupies the
        // entire screen below the menu bar. This is v1 heuristic — good enough for a backdrop tag.
        const Rect16 &boundsRef = cb.ok ? cb : sb;
        bool isDesktop = !isDialog && screenW > 0 && screenH > 0
                      && boundsRef.left <= 0 && boundsRef.top <= 40
                      && boundsRef.right >= screenW - 1 && boundsRef.bottom >= screenH - 1;

        if (idx) windows_json += ",";
        char w[256];
        snprintf(w, sizeof(w),
            "{\"index\":%d,\"ptr\":\"0x%08x\",\"title\":\"", idx, win);
        windows_json += w;
        windows_json += json_escape(title);
        snprintf(w, sizeof(w),
            "\",\"windowClass\":\"%s\",\"modality\":\"%s\",\"wdefVariant\":%d,\"isDialog\":%s,"
            "\"active\":%s,\"visible\":%s,\"collapsed\":false,",
            isDialog ? "dialog" : "document", modality, wdefVariant,
            isDialog ? "true" : "false", active ? "true" : "false", visible ? "true" : "false");
        windows_json += w;
        // #1045: `modality` is an INFERENCE from `wdefVariant`, not a measurement -- name the
        // source explicitly (same convention as Plan 2e's rectSource/textSource) so a consumer
        // never has to guess whether a field is measured or derived.
        if (isDialog) windows_json += "\"modalitySource\":\"wdefVariant\",";
        append_rect(windows_json, "contentBounds", cb.ok ? cb : sb);
        windows_json += ",";
        append_rect(windows_json, "structBounds", sb.ok ? sb : cb);
        if (isDesktop) windows_json += ",\"role\":\"desktop\"";
        if (suspect) windows_json += ",\"suspect\":true";
        if (isDialog) {
            int32 refcon = (int32)ui_read_4(win + kWinRefCon);
            // DialogRecord.aDefItem (+0xA8..+0xA9) sits past the 0xA0-validated WindowRecord;
            // guard against 32-bit wrap and unmapped pages so a short/edge record defaults to 0.
            int16 defItem = 0;
            if (win <= 0xffffffffu - kDlgDefItem && ui_extent_ok(win + kDlgDefItem, 2)) {
                try {
                    defItem = (int16)ui_read_2(win + kDlgDefItem);
                } catch (const UIReadRefused &) {
                    defItem = 0;
                }
            }
            char dd[64];
            snprintf(dd, sizeof(dd), ",\"refCon\":%d,\"defaultItem\":%d,", refcon, defItem);
            windows_json += dd;
            int ox = cb.ok ? cb.left : sb.left;            // content-region top-left = local->global origin
            int oy = cb.ok ? cb.top  : sb.top;
            serialize_dialog_items(win, ox, oy, defItem, visible, screenW, screenH, windows_json);
        } else {
            // Non-dialog windows (document, movable-modal, etc.) may have controls (buttons, etc.)
            // in their WindowRecord.controlList chain. Walk it and emit an "items" array so
            // find_item/click_item work on these windows too. Dialog windows stay on the DITL path.
            int ox = cb.ok ? cb.left : sb.left;
            int oy = cb.ok ? cb.top  : sb.top;
            windows_json += ",";
            serialize_window_controls(win, ox, oy, visible, screenW, screenH, windows_json);
        }
        windows_json += "}";
        idx++;
        if (idx > 256) break;     // runaway guard
    }

    // Assemble final JSON: modalActive depends on the front VISIBLE window discovered above (its
    // own established semantics, unchanged by #1045). frontWindowIsDialogRecord is a DIFFERENT,
    // independent fact -- the raw WindowList head's windowKind==2 check, computed above with no
    // visibility filter, so it can disagree with modalActive/[APP] exactly when that's the truth
    // (a hidden-but-linked dialog at the head). It is null only when the raw head itself couldn't
    // be measured (no head / unmapped), not when there's merely no *visible* window.
    // #1045: modalActive is kept for compatibility but is a WDEF-variant INFERENCE (see above) --
    // it is NOT the mechanical "is the front window a DialogRecord" fact that [APP]'s own modal=
    // check reports. frontWindowIsDialogRecord is that mechanical fact, computed the same way
    // ([APP]'s windowKind==2 check in emul_op.cpp: the raw list head, unconditionally), so a
    // consumer can see the two disagree instead of trusting whichever one it read first.
    char tail[160];
    if (front_index >= 0 && front_dialog_record_measured)
        snprintf(tail, sizeof(tail), "\"modalActive\":%s,\"frontWindowIsDialogRecord\":%s,\"windows\":[",
            front_is_modal ? "true" : "false", front_is_dialog_record ? "true" : "false");
    else if (front_index >= 0)
        snprintf(tail, sizeof(tail), "\"modalActive\":%s,\"frontWindowIsDialogRecord\":null,\"windows\":[",
            front_is_modal ? "true" : "false");
    else if (front_dialog_record_measured)
        snprintf(tail, sizeof(tail), "\"modalActive\":false,\"frontWindowIsDialogRecord\":%s,\"windows\":[",
            front_is_dialog_record ? "true" : "false");
    else
        snprintf(tail, sizeof(tail), "\"modalActive\":false,\"frontWindowIsDialogRecord\":null,\"windows\":[");
    j += tail;
    j += windows_json;
    snprintf(tail, sizeof(tail), "],\"frontWindowIndex\":%d", front_index);
    j += tail;
    std::string front_app;
    if (read_cur_ap_name_utf8(front_app)) {
        j += ",\"frontApp\":\"";
        j += json_escape(front_app);
        j += "\"";
    } else {
        j += ",\"frontApp\":null";
    }
    j += "}";
    return j;
}

// Refusal is explicit and carries no window/menu verdict. Foreground authority
// is withheld below even if the Process Manager identity bracket itself succeeds.
static std::string serialize_snapshot(const std::string &nonce) {
    UIReadScope scope;
    try { return serialize_snapshot_raw(nonce); }
    catch (const UIReadRefused &r) {
        char details[192];
        snprintf(details,sizeof(details),"\",\"snapshotStatus\":\"UNAVAILABLE\",\"snapshotReason\":\"guest-read-refused\",\"refusedAddress\":\"%08x\",\"refusedLength\":%u}",r.address,r.length);
        return "{\"schemaVersion\":1,\"nonce\":\""+json_escape(nonce)+details;
    }
}

// --- transport: poll request file, write artifacts atomically, sentinel last ---

static std::string read_file(const std::string &path) {
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) return "";
    std::string s; char buf[4096]; size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) s.append(buf, n);
    fclose(f);
    return s;
}

// Write `content` to `dir/name` atomically (temp in same dir + rename).
static bool write_atomic(const std::string &dir, const char *name, const std::string &content) {
    std::string tmp = dir + "/." + name + ".tmp";
    std::string dst = dir + "/" + name;
    FILE *f = fopen(tmp.c_str(), "wb");
    if (!f) return false;
    const bool complete = fwrite(content.data(), 1, content.size(), f) == content.size();
    const bool closed = fclose(f) == 0;
    if (complete && closed && rename(tmp.c_str(), dst.c_str()) == 0) return true;
    unlink(tmp.c_str());
    return false;
}

// Extract a flat JSON string value: "key":"value" (no nesting/escapes in our request file).
static std::string json_str_field(const std::string &j, const char *key) {
    std::string k = std::string("\"") + key + "\"";
    size_t p = j.find(k);
    if (p == std::string::npos) return "";
    p = j.find('"', p + k.size());          // opening quote of value
    if (p == std::string::npos) return "";
    size_t e = j.find('"', p + 1);
    if (e == std::string::npos) return "";
    return j.substr(p + 1, e - p - 1);
}

struct ForegroundRequestOptions {
    bool dialog_text = false;
    bool contract_phase = false;
};

// Shared flat JSON request parser for both NS_UI_DUMP_DIR and RPC_METHOD_UI_SNAPSHOT.
// Rejects duplicates, escapes, nested/unknown fields, combined processes+ownership,
// dialogText/contractPhase without ownership, and trailing bytes.
static bool parse_snapshot_request(const std::string &body, std::string &nonce,
                                   ns_ui_snapshot::RequestOptions &options,
                                   bool require_nonce) {
    options = ns_ui_snapshot::RequestOptions{};
    nonce.clear();
    if (body.size() > 1024) return false;
    size_t p = 0;
    auto space = [&]() {
        while (p < body.size() && (body[p] == ' ' || body[p] == '\t' ||
                                  body[p] == '\r' || body[p] == '\n')) ++p;
    };
    auto take = [&](char c) {
        space();
        if (p == body.size() || body[p] != c) return false;
        ++p; return true;
    };
    auto string = [&](std::string &out) {
        if (!take('"')) return false;
        out.clear();
        while (p < body.size() && body[p] != '"') {
            unsigned char c = body[p++];
            if (c < 0x20 || c == '\\' || out.size() == 64) return false;
            out += static_cast<char>(c);
        }
        return take('"');
    };
    bool seen_nonce = false, seen_processes = false, seen_ownership = false;
    bool seen_backends = false, seen_screen = false;
    if (!take('{')) return false;
    for (;;) {
        std::string key, value;
        if (!string(key) || !take(':')) return false;
        if (key == "nonce") {
            if (seen_nonce || !string(nonce) || nonce.empty() ||
                nonce.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_") != std::string::npos)
                return false;
            seen_nonce = true;
        } else if (key == "processes") {
            if (seen_processes || !string(value) || value != "census-v1") return false;
            seen_processes = true;
            options.wants_processes = true;
        } else if (key == "ownership") {
            if (seen_ownership || !string(value) || value != "foreground-v1") return false;
            seen_ownership = true;
            options.wants_ownership = true;
        } else if (key == "dialogText") {
            if (options.dialog_text || !string(value) || value != "static-v1") return false;
            options.dialog_text = true;
        } else if (key == "contractPhase") {
            if (options.contract_phase || !string(value) || value != "wp3-stage1-v1") return false;
            options.contract_phase = true;
        } else if (key == "backends") {
            if (seen_backends || !take('[') || !string(value) || value != "A" || !take(']')) return false;
            seen_backends = true;
        } else if (key == "screenshot") {
            if (seen_screen) return false;
            space();
            if (body.compare(p, 5, "false") == 0) p += 5;
            else if (body.compare(p, 4, "true") == 0) p += 4;
            else return false;
            seen_screen = true;
        } else return false;
        if (take('}')) break;
        if (!take(',')) return false;
    }
    space();
    if (p != body.size()) return false;
    if (require_nonce && !seen_nonce) return false;
    if (options.wants_processes && options.wants_ownership) return false;
    if ((options.dialog_text || options.contract_phase) && !options.wants_ownership) return false;
    return true;
}

static bool query_request_nonce(const std::string &body, std::string &nonce,
                                const char *query_key, const char *query_value,
                                ForegroundRequestOptions *options = nullptr) {
    ns_ui_snapshot::RequestOptions parsed;
    if (!parse_snapshot_request(body, nonce, parsed, true)) return false;
    if (strcmp(query_key, "processes") == 0 && strcmp(query_value, "census-v1") == 0) {
        return parsed.wants_processes && !parsed.wants_ownership &&
               !parsed.dialog_text && !parsed.contract_phase;
    }
    if (strcmp(query_key, "ownership") == 0 && strcmp(query_value, "foreground-v1") == 0) {
        if (!parsed.wants_ownership || parsed.wants_processes) return false;
        if (options) {
            options->dialog_text = parsed.dialog_text;
            options->contract_phase = parsed.contract_phase;
        } else if (parsed.dialog_text || parsed.contract_phase) {
            return false;
        }
        return true;
    }
    return false;
}

static bool census_request_nonce(const std::string &body, std::string &nonce) {
    return query_request_nonce(body, nonce, "processes", "census-v1");
}

// Selection is a bounded read-only DITL walk, not text authority. The CPU-owned
// provider must independently GetDialogItem/type-check every selected item.
static std::string requested_dialog_text(UIDialogText provider, const std::string &nonce) {
    const char *gate=getenv("NS_UI_DIALOG_TEXT");
    const char *why="disabled";
    UIReadScope scope;
    try {
    if (gate && strcmp(gate,"1")==0 && provider) {
        uint32 w=ui_read_4(kWindowList);
        if (guest_ptr_ok(w) && guest_range_ok(w+0xab) && ui_read_2(w+kWinKind)==2 &&
            ui_read_1(w+kWinVisible) && ui_read_1(w+kWinHilited)) {
            uint32 h=ui_read_4(w+kDlgItems);
            if (guest_ptr_ok(h) && guest_range_ok(h+3)) {
                uint32 d=ui_read_4(h);
                if (guest_ptr_ok(d) && guest_range_ok(d+1)) {
                    int count=int16_t(ui_read_2(d))+1;
                    uint32 p=d+2; std::vector<unsigned> indices;
                    std::string inventory;
                    bool valid=count>0 && count<=255;
                    for(int i=0; valid && i<count; ++i) {
                        if (!guest_ptr_ok(p) || !guest_range_ok(p+13)) { valid=false; break; }
                        unsigned len=ui_read_1(p+13), type=ui_read_1(p+12);
                        if (!guest_range_ok(p+13+len)) {valid=false;break;}
                        const uint8 *raw=ui_read_span(p,14+len);
                        inventory.append(reinterpret_cast<const char *>(raw),14+len);
                        // Skip a static item the Dialog Manager has hidden.
                        // HideDialogItem moves an item off-screen by adding
                        // 16384 to its local rect's left/right, the same rule
                        // the snapshot uses for `hidden` (serialize_dialog_items).
                        // Plain terms: a hidden, empty placeholder (IE's Error
                        // dialog item 6, #3643) used to refuse the whole reply
                        // with text-extent although the user cannot see it.
                        // Deliberate limits: only left >= 16384 counts (not the
                        // looser ShowDialogItem > 8192 test), so a doubtful item
                        // is still selected and the provider still refuses a
                        // VISIBLE empty item. Skipping an item does not make
                        // the remaining text authoritative; the provider's own
                        // GetDialogItem/extent/identity checks still decide, and
                        // the inventory below still covers every item, hidden
                        // ones included.
                        const bool hidden=int16_t(ui_read_2(p+6))>=16384;
                        if ((type&0x7f)==8 && !hidden) indices.push_back(i+1);
                        if (indices.size()>4) {valid=false;break;}
                        p+=14+len; if(p&1)++p;
                    }
                    if(valid && !indices.empty()) {
                        const std::string result=provider(w,indices,nonce);
                        // Selection cannot silently omit a changed/added static
                        // item while nested guest calls leave the same PSN/window.
                        // This read-only inventory check is not text authority.
                        if(ui_read_4(kWindowList)==w && ui_read_4(w+kDlgItems)==h &&
                           ui_read_4(h)==d && int16_t(ui_read_2(d))+1==count) {
                            uint32 q=d+2; std::string after;
                            for(int i=0;i<count;++i) {
                                unsigned len=ui_read_1(q+13);
                                const uint8 *raw=ui_read_span(q,14+len);
                                after.append(reinterpret_cast<const char *>(raw),14+len);
                                q+=14+len;if(q&1)++q;
                            }
                            if(after==inventory) return result;
                        }
                        why="dialog-inventory-changed";
                    }
                }
            }
        }
        if(strcmp(why,"disabled")==0)why="front-dialog-or-items-unavailable";
    } else if (!provider) why="no-idle-provider";
    } catch (const UIReadRefused &) { why="guest-read-refused"; }
    return "{\"schemaVersion\":1,\"source\":\"GetDialogItemText\",\"nonce\":"+
        ns_process_census::quoted(nonce)+",\"status\":\"UNAVAILABLE\",\"complete\":false,\"reason\":"+
        ns_process_census::quoted(why)+"}";
}

static std::string build_process_census_payload(const std::string &nonce, UIProcessCensus census) {
    const char *gate = getenv("NS_UI_PROCESS_CENSUS");
    // Both the environment and this one request must opt in. Merely enabling
    // normal UI dumps or asking through plain RPC retains the read-only Backend A.
    if (gate && strcmp(gate, "1") == 0 && census) {
        return census(nonce);
    }
    return "{\"schemaVersion\":1,\"source\":\"ProcessManager\",\"nonce\":\"" +
           json_escape(nonce) + "\",\"status\":\"UNAVAILABLE\",\"complete\":false,\"reason\":\"" +
           (census ? "disabled" : "no-idle-provider") + "\"}";
}

static std::string build_foreground_payload(const std::string &nonce,
                                            const ns_ui_snapshot::RequestOptions &options,
                                            std::chrono::steady_clock::time_point began,
                                            UIForegroundSnapshot foreground,
                                            UIDialogText dialog_text,
                                            bool &should_defer) {
    using Clock = std::chrono::steady_clock;
    should_defer = false;
    ns_ui_foreground::Capture capture;
    std::string phase;
    const bool wrong_owner = options.contract_phase && ns_ct_on() && !ns_wp3_phase::on_owner();
    const char *gate = getenv("NS_UI_FOREGROUND_SNAPSHOT");
    if (wrong_owner) {
        capture.reason = "wrong-owner";
    } else if (!gate || strcmp(gate, "1") != 0 || !foreground) {
        capture.reason = foreground ? "disabled" : "no-idle-provider";
    } else if (Clock::now() - began >= std::chrono::milliseconds(2500)) {
        capture.reason = "foreground-budget";
        capture.state = ns_ui_foreground::State::defer;
    } else {
        capture = foreground([&]() {
            // Take the phase sample before guest calls for dialog text or
            // the trailing identity check can advance the counters.
            if (options.contract_phase) phase = ns_wp3_phase::snapshot();
            std::string snapshot = serialize_snapshot(nonce);
            if (options.dialog_text &&
                    snapshot.find("\"snapshotStatus\":\"UNAVAILABLE\"") == std::string::npos) {
                const std::string text = requested_dialog_text(dialog_text, nonce);
                snapshot.pop_back();
                snapshot += ",\"dialogText\":" + text + "}";
            }
            return snapshot;
        });
    }
    // Background idle callbacks expose their own low-memory windows, even
    // while Finder remains frontmost. Let the SAME request wait for a
    // qualified foreground context, within the original 2.5s budget.
    if (Clock::now() - began >= std::chrono::milliseconds(2500) &&
            capture.state != ns_ui_foreground::State::unavailable) {
        capture.state = ns_ui_foreground::State::defer;
        capture.reason = "foreground-budget";
        capture.snapshot.clear();
    }
    if (capture.state == ns_ui_foreground::State::defer &&
            Clock::now() - began < std::chrono::milliseconds(2500)) {
        should_defer = true;
        return std::string();
    }
    std::string snapshot = wrong_owner
        ? "{\"schemaVersion\":1,\"nonce\":\"" + json_escape(nonce) + "\"}"
        : capture.snapshot.empty() ? serialize_snapshot(nonce) : capture.snapshot;
    if (snapshot.find("\"snapshotStatus\":\"UNAVAILABLE\"") != std::string::npos) {
        capture.state = ns_ui_foreground::State::unavailable;
        capture.reason = "snapshot-read-refused";
    }
    snapshot.pop_back();
    snapshot += ",\"uiOwnership\":" + ns_ui_foreground::evidence(capture, nonce);
    if (options.contract_phase) {
        if (!ns_ct_on()) phase = ns_wp3_phase::unavailable("disabled");
        else if (wrong_owner) phase = ns_wp3_phase::unavailable("wrong-owner");
        else if (capture.state != ns_ui_foreground::State::qualified || phase.empty())
            phase = ns_wp3_phase::unavailable("foreground-unqualified");
        snapshot += ",\"contractPhase\":" + phase;
    }
    snapshot += "}";
    return snapshot;
}

void ui_introspect_service(UIProcessCensus census, UIForegroundSnapshot foreground, UIDialogText dialog_text) {
#ifndef NS_UI_INTROSPECT_OFFLINE_HARNESS
    // Allow NS_SEAMLESS_PROBE=1 to sample Layer-1 window state at idle once desktop is ready,
    // even when NS_UI_DUMP_DIR and NS_SEAMLESS overlay mode are off.
    if (getenv("NS_SEAMLESS_PROBE") != nullptr) {
        static int probe_gate = -1;
        if (probe_gate < 0) {
            const char *p = getenv("NS_SEAMLESS_PROBE");
            probe_gate = (p && strcmp(p, "1") == 0) ? 1 : 0;
        }
        if (probe_gate == 1 && &EmulOpGuestDesktopReady != nullptr && EmulOpGuestDesktopReady()) {
            static unsigned idle_div = 0;
            if ((idle_div++ % 30u) == 0u) {
                int sw = 0, sh = 0;
                {
                    UIReadScope pin_scope;
                    try {
                        if (guest_range_ok(kCrsrPin + 7)) {
                            int16 t = (int16)ui_read_2(kCrsrPin + 0);
                            int16 l = (int16)ui_read_2(kCrsrPin + 2);
                            int16 b = (int16)ui_read_2(kCrsrPin + 4);
                            int16 r = (int16)ui_read_2(kCrsrPin + 6);
                            sw = r - l;
                            sh = b - t;
                        }
                    } catch (const UIReadRefused &) {
                        sw = 0; sh = 0;
                    }
                }
                if (sw > 0 && sh > 0 && sw <= 8192 && sh <= 8192) {
                    std::vector<uint8_t> probe_mask;
                    uint64_t probe_ver = 0;
                    SeamlessMaskStats probe_stats = {};
                    (void)ns_seamless_collect_mask(sw, sh, &probe_mask, &probe_ver, &probe_stats);
                }
            }
        }
    }
#endif
    // A nested guest query can revisit idle. It must not consume another request
    // or replace the outer request's payload/sentinel while the query is active.
    static bool active = false;
    if (active) return;
    const char *dir_c = getenv("NS_UI_DUMP_DIR");
    if (!dir_c || !*dir_c) return;          // feature off -> zero cost
    std::string dir = dir_c;
    std::string req = dir + "/ns_ui.req";

    if (access(req.c_str(), F_OK) != 0) return;   // no pending request

    active = true;
    struct Reset { bool &v; ~Reset() { v = false; } } reset{active};
    std::string consumed = dir + "/.ns_ui.req.consumed";
    if (rename(req.c_str(), consumed.c_str()) != 0) return;
    const std::string pending = read_file(consumed);
    if (json_str_field(pending, "ownership") == "foreground-v1") {
        std::string nonce;
        ForegroundRequestOptions fg_options;
        if (!query_request_nonce(pending, nonce, "ownership", "foreground-v1", &fg_options)) return;
        using Clock = std::chrono::steady_clock;
        static std::string token;
        static Clock::time_point began;
        const std::string identity = dir + "/" + nonce;
        if (token != identity) { token = identity; began = Clock::now(); }
        ns_ui_snapshot::RequestOptions req_opts;
        req_opts.wants_ownership = true;
        req_opts.dialog_text = fg_options.dialog_text;
        req_opts.contract_phase = fg_options.contract_phase;
        bool should_defer = false;
        std::string snapshot = build_foreground_payload(nonce, req_opts, began, foreground, dialog_text, should_defer);
        if (should_defer) {
            // Restore only if no newer request arrived. link's EEXIST is an
            // atomic refusal: a check-then-rename could consume/overwrite the
            // host's replacement request between its check and its mutation.
            link(consumed.c_str(), req.c_str());
            unlink(consumed.c_str());
            return;
        }
        // Nested execution can overlap a host timeout/new request. The claimed
        // file is already ours; discard its result rather than consume the new
        // request. A later race can publish only our old nonce, which consumers
        // refuse, never the replacement nonce.
        if (access(req.c_str(), F_OK) == 0) { unlink(consumed.c_str()); return; }
        if (write_atomic(dir, "ns_ui.A.json", snapshot))
            write_atomic(dir, "ns_ui.done", "{\"nonce\":\"" + nonce + "\"}");
        return;
    }
    // The ordinary/census request was claimed exactly once above.
    std::string body = pending;
    std::string nonce = json_str_field(body, "nonce");
    const bool wants_processes = json_str_field(body, "processes") == "census-v1";
    // Census requests require a full unmodified binding token. Refuse missing,
    // oversized or escaped nonces instead of silently truncating their identity.
    if (wants_processes && !census_request_nonce(body, nonce)) {
        fprintf(stderr, "[PROCESS-CENSUS] REFUSED reason=invalid-request\n");
        return;
    }
    if (nonce.size() > 64) nonce.resize(64);

    // Backend A only in Plan 1 (ignore "backends"/"screenshot" until Plans 2-3).
    std::string snapshot = serialize_snapshot(nonce);
    if (wants_processes) {
        std::string result = build_process_census_payload(nonce, census);
        snapshot.pop_back();
        snapshot += ",\"processCensus\":" + result + "}";
    }
    if (!write_atomic(dir, "ns_ui.A.json", snapshot))
        return;                              // data write failed -> no sentinel (consumer times out)
    write_atomic(dir, "ns_ui.done", std::string("{\"nonce\":\"") + json_escape(nonce) + "\"}");
}

// C2.0 RPC: return a guest UI snapshot as JSON string (direct offline serialization;
// preserved for standalone serializer tests that run without a guest CPU thread).
extern "C" void ns_ui_snapshot_json(char *buf, int bufsz) {
    std::string json = serialize_snapshot("rpc");
    if ((int)json.size() >= bufsz) json.resize(bufsz - 1);
    memcpy(buf, json.c_str(), json.size() + 1);
}

// CPU-thread atomic mailbox transport for RPC_METHOD_UI_SNAPSHOT.
// The RPC thread enqueues a request and wakes the CPU thread if idle; the CPU thread
// checks has_pending() via a single relaxed atomic load and serializes on its own thread.
static ns_ui_snapshot::Mailbox g_rpc_mailbox;
static std::atomic<UISnapshotWakeHook> g_rpc_wake_hook{nullptr};

void ns_ui_snapshot_set_wake_hook(UISnapshotWakeHook hook) {
    g_rpc_wake_hook.store(hook, std::memory_order_release);
}

extern "C" int ns_ui_snapshot_mailbox_pending(void) {
    return g_rpc_mailbox.has_pending() ? 1 : 0;
}

extern "C" void ns_ui_snapshot_mailbox_service(void) {
    if (!g_rpc_mailbox.has_pending()) {
        return;
    }
    if (!g_rpc_mailbox.claim_for_cpu(false)) {
        return;
    }
    g_rpc_mailbox.writer_reply() = serialize_snapshot(g_rpc_mailbox.writer_nonce());
    g_rpc_mailbox.complete();
}

void ns_ui_snapshot_mailbox_service_idle(UIProcessCensus census,
                                         UIForegroundSnapshot foreground,
                                         UIDialogText dialog_text) {
    if (!g_rpc_mailbox.has_pending()) {
        return;
    }
    if (!g_rpc_mailbox.claim_for_cpu(true)) {
        return;
    }
    const std::string nonce = g_rpc_mailbox.writer_nonce();
    const ns_ui_snapshot::RequestOptions options = g_rpc_mailbox.writer_options();
    const auto began = g_rpc_mailbox.writer_began();
    if (options.wants_ownership) {
        bool should_defer = false;
        std::string snapshot = build_foreground_payload(nonce, options, began, foreground, dialog_text, should_defer);
        if (should_defer) {
            g_rpc_mailbox.defer_to_pending();
            return;
        }
        g_rpc_mailbox.writer_reply() = std::move(snapshot);
        g_rpc_mailbox.complete();
        return;
    }
    std::string snapshot = serialize_snapshot(nonce);
    if (options.wants_processes) {
        std::string result = build_process_census_payload(nonce, census);
        snapshot.pop_back();
        snapshot += ",\"processCensus\":" + result + "}";
    }
    g_rpc_mailbox.writer_reply() = std::move(snapshot);
    g_rpc_mailbox.complete();
}

static std::string make_rpc_unavailable_json(const std::string &nonce, const char *reason) {
    return "{\"schemaVersion\":1,\"nonce\":\"" + json_escape(nonce) +
           "\",\"snapshotStatus\":\"UNAVAILABLE\",\"snapshotReason\":\"" +
           json_escape(reason) + "\"}";
}

uint32_t ns_ui_snapshot_rpc_default_timeout_ms(const std::string &caller_arg) {
    std::string nonce;
    ns_ui_snapshot::RequestOptions options;
    size_t first = 0;
    while (first < caller_arg.size() &&
           (caller_arg[first] == ' ' || caller_arg[first] == '\t' ||
            caller_arg[first] == '\r' || caller_arg[first] == '\n')) {
        ++first;
    }
    if (first < caller_arg.size() && caller_arg[first] == '{') {
        if (!parse_snapshot_request(caller_arg, nonce, options, false)) {
            return 1000u;
        }
        return options.requires_idle() ? 3500u : 1000u;
    }
    return 1000u;
}

std::string ns_ui_snapshot_rpc(const std::string &caller_arg, uint32_t timeout_ms) {
    std::string nonce;
    ns_ui_snapshot::RequestOptions options;
    size_t first = 0;
    while (first < caller_arg.size() &&
           (caller_arg[first] == ' ' || caller_arg[first] == '\t' ||
            caller_arg[first] == '\r' || caller_arg[first] == '\n')) {
        ++first;
    }
    if (first < caller_arg.size() && caller_arg[first] == '{') {
        if (!parse_snapshot_request(caller_arg, nonce, options, false)) {
            std::string fallback = json_str_field(caller_arg, "nonce");
            if (fallback.size() > 64) fallback.resize(64);
            if (fallback.empty()) fallback = "rpc";
            return make_rpc_unavailable_json(fallback, "invalid-request");
        }
    } else {
        nonce = caller_arg;
        if (nonce.size() > 64) {
            nonce.resize(64);
        }
    }
    const uint32_t effective_timeout = (timeout_ms > 0)
        ? timeout_ms
        : (options.requires_idle() ? 3500u : 1000u);
    UISnapshotWakeHook wake = g_rpc_wake_hook.load(std::memory_order_acquire);
    std::string effective_nonce;
    if (!g_rpc_mailbox.request(nonce, &effective_nonce, options)) {
        const std::string fallback = nonce.empty() ? std::string("rpc") : nonce;
        return make_rpc_unavailable_json(fallback, "snapshot-busy");
    }
    if (!wake || !wake()) {
        g_rpc_mailbox.cancel();
        return make_rpc_unavailable_json(effective_nonce, "cpu-not-running");
    }
    if (!g_rpc_mailbox.wait_ready(effective_timeout)) {
        g_rpc_mailbox.cancel();
        return make_rpc_unavailable_json(effective_nonce, "snapshot-timeout");
    }
    std::string reply;
    if (!g_rpc_mailbox.take(reply)) {
        return make_rpc_unavailable_json(effective_nonce, "snapshot-unavailable");
    }
    return reply;
}

ns_ui_snapshot::Mailbox &ns_ui_snapshot_mailbox_for_test(void) {
    return g_rpc_mailbox;
}

#ifndef NS_UI_INTROSPECT_OFFLINE_HARNESS
static bool seamless_guest_read(void *, uint32_t ea, void *dst, size_t len) {
    if (len == 0) return true;
    if (!dst || uint64_t(ea) + len > 0x100000000ULL || len > 1048576u) return false;
    uint8_t *out = static_cast<uint8_t *>(dst);
#if defined(EMULATED_PPC) && EMULATED_PPC
    const bool xlate_on = (&ns_xlate_armed != nullptr && ns_xlate_armed != 0);
    const bool on_cpu_thread = (&ns_cpu_execution_tls_active != nullptr &&
                                ns_cpu_execution_tls_active != nullptr &&
                                ns_cpu_execution_tls_active());
    const bool s1_low = (&ns_s1_low_armed != nullptr &&
                         __atomic_load_n(&ns_s1_low_armed, __ATOMIC_ACQUIRE) != 0 &&
                         &ns_m18_natmem_emu_base != nullptr &&
                         ns_m18_natmem_emu_base != 0);
    // Never inspect ns_xlate_hle_scope or touch ui_read_span() / ns_xlate_hle_host /
    // pml_live off the CPU thread. Under Coherent XLATE, resolve low-mem [0, 0x3000)
    // via S1a / physical [0, 0x3000) and >= 0x3000 via ns_xlate_host_thread_pa().
    if (xlate_on) {
        for (size_t done = 0; done < len;) {
            const uint32_t cur = ea + static_cast<uint32_t>(done);
            const uint32_t page_left = 4096u - (cur & 4095u);
            uint32_t chunk = (len - done) < page_left ? static_cast<uint32_t>(len - done) : page_left;
            if (cur < 0x3000u) {
                const uint32_t low_left = 0x3000u - cur;
                if (chunk > low_left)
                    chunk = low_left;
                if (s1_low) {
                    const uint8_t *low = reinterpret_cast<const uint8_t *>(
                        static_cast<uintptr_t>(ns_m18_natmem_emu_base) + cur);
                    memcpy(out + done, low, chunk);
                } else {
                    if (cur < RAMBase || uint64_t(cur) + chunk > uint64_t(RAMBase) + RAMSize)
                        return false;
                    for (uint32_t i = 0; i < chunk; ++i)
                        out[done + i] = static_cast<uint8_t>(vm_phys_read_memory_1(cur + i));
                }
                done += chunk;
                continue;
            }
            if (ns_xlate_host_thread_pa == nullptr)
                return false;
            uint32_t pa = 0;
            const int r = ns_xlate_host_thread_pa(cur, &pa);
            if (r <= 0)
                return false;
            if (pa < RAMBase || uint64_t(pa) + chunk > uint64_t(RAMBase) + RAMSize)
                return false;
            for (uint32_t i = 0; i < chunk; ++i)
                out[done + i] = static_cast<uint8_t>(vm_phys_read_memory_1(pa + i));
            done += chunk;
        }
        return true;
    }
    if (!on_cpu_thread) {
        // Off-CPU-thread with ns_xlate_armed == 0 (VM-off / OldWorld / pre-MMU):
        // stay off ui_read_span() / pml_live and read bounded physical/S1a RAM.
        for (size_t done = 0; done < len;) {
            const uint32_t cur = ea + static_cast<uint32_t>(done);
            const uint32_t page_left = 4096u - (cur & 4095u);
            uint32_t chunk = (len - done) < page_left ? static_cast<uint32_t>(len - done) : page_left;
            if (cur < 0x3000u && s1_low) {
                const uint32_t low_left = 0x3000u - cur;
                if (chunk > low_left)
                    chunk = low_left;
                const uint8_t *low = reinterpret_cast<const uint8_t *>(
                    static_cast<uintptr_t>(ns_m18_natmem_emu_base) + cur);
                memcpy(out + done, low, chunk);
                done += chunk;
                continue;
            }
            if (cur < RAMBase || uint64_t(cur) + chunk > uint64_t(RAMBase) + RAMSize)
                return false;
            for (uint32_t i = 0; i < chunk; ++i)
                out[done + i] = static_cast<uint8_t>(vm_phys_read_memory_1(cur + i));
            done += chunk;
        }
        return true;
    }
    for (size_t done = 0; done < len;) {
        const uint32_t cur = ea + static_cast<uint32_t>(done);
        const uint32_t page_left = 4096u - (cur & 4095u);
        const uint32_t chunk = (len - done) < page_left ? static_cast<uint32_t>(len - done) : page_left;
        const uint8 *guest = ns_hle_guest_span_access(
            NS_HLE_SITE_UI_SNAPSHOT, cur, chunk, VMGB_ACCESS_READ);
        if (!guest)
            return false;
        memcpy(out + done, guest, chunk);
        done += chunk;
    }
    return true;
#else
    if (ea < RAMBase || uint64_t(ea) + len > uint64_t(RAMBase) + RAMSize)
        return false;
    const uint8_t *host = reinterpret_cast<const uint8_t *>(Mac2HostAddr(ea));
    if (!host)
        return false;
    memcpy(out, host, len);
    return true;
#endif
}

bool ns_seamless_collect_mask(int width, int height,
                              std::vector<uint8_t> *out_mask,
                              uint64_t *out_version,
                              SeamlessMaskStats *out_stats) {
    if (width <= 0 || height <= 0 || width > 8192 || height > 8192 || !out_mask)
        return false;
    if (RAMSize == 0)
        return false;
    if (&EmulOpGuestDesktopReady != nullptr && !EmulOpGuestDesktopReady())
        return false;

    SeamlessMaskStats stats = {};
    const bool ok = seamless::CollectMask(width, height, seamless_guest_read, nullptr, out_mask, &stats);
    if (out_stats)
        *out_stats = stats;
    if (!ok)
        return false;

    if (out_version)
        *out_version = seamless::HashMask(*out_mask);

    static int probe_enabled = -1;
    if (probe_enabled < 0) {
        const char *env = getenv("NS_SEAMLESS_PROBE");
        probe_enabled = (env && strcmp(env, "1") == 0) ? 1 : 0;
    }
    if (probe_enabled == 1) {
        static std::mutex probe_mu;
        static bool has_logged = false;
        static SeamlessMaskStats last_stats = {};
        static unsigned log_count = 0;
        std::lock_guard<std::mutex> lock(probe_mu);
        const bool changed = !has_logged ||
            stats.layers_visited != last_stats.layers_visited ||
            stats.windows_visited != last_stats.windows_visited ||
            stats.windows_drawn != last_stats.windows_drawn ||
            stats.mbar_h != last_stats.mbar_h ||
            stats.open_menu_active != last_stats.open_menu_active ||
            stats.mask_pixels != last_stats.mask_pixels ||
            stats.refused != last_stats.refused;
        if (changed && log_count < 32u) {
            has_logged = true;
            last_stats = stats;
            ++log_count;
            fprintf(stderr,
                    "[SEAMLESS-PROBE] layers=%u windows=%u drawn=%u mbar_h=%u "
                    "open_menu=%u mask_pixels=%llu refused=%u\n",
                    stats.layers_visited, stats.windows_visited, stats.windows_drawn,
                    stats.mbar_h, stats.open_menu_active,
                    static_cast<unsigned long long>(stats.mask_pixels),
                    stats.refused);
            fflush(stderr);
        }
    }
    return true;
}
#endif
