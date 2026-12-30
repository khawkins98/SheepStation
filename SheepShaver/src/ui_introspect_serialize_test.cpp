// Offline unit test for the MEMORY-WALKING serializers in ui_introspect.cpp — no emulator link.
//
// Why this exists: the serializers (serialize_snapshot / _window_controls / _dialog_items / _menu_bar)
// read guest memory via ReadMacInt*/Mac2HostAddr and were previously validated only by booting. This
// harness compiles the REAL ui_introspect.cpp against a flat big-endian mock RAM (stub sysdeps.h /
// cpu_emulation.h on the include path) and asserts the JSON for hand-built Toolbox structures — so each
// offset is a regression-tested fact. Closes the test-debt tracked in
// docs/archive/2026-06/planning/UI-INTROSPECTION-REVIEW-SYNTHESIS.md.
//
// Build/run: make -C SheepShaver ui-introspect-serialize-test
//   c++ -std=c++17 -I src/uitest -o /tmp/x src/ui_introspect_serialize_test.cpp && /tmp/x
#include "cpu_emulation.h"   // stub: types + ReadMacInt*/Mac2HostAddr + extern RAMBase/RAMSize/MOCK_RAM

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <vector>

// The three globals the cpu_emulation.h stub declares extern.
uint8 *MOCK_RAM = nullptr;
uint32 RAMBase  = 0;
uint32 RAMSize  = 0;

#include "include/hle_guest_span.h"
#include "include/vm_guest_buffer.h"
static std::vector<std::pair<uint32,uint32>> ui_denied;
static unsigned ui_read_checks=0;
extern "C" uint8_t *ns_hle_guest_span_access(int site, uint32_t address, uint32_t length, int access) {
    if (site != NS_HLE_SITE_UI_SNAPSHOT || access != VMGB_ACCESS_READ) std::abort();
    ++ui_read_checks;
    if (uint64_t(address)+length > RAMSize) return nullptr;
    for (auto r:ui_denied) if (uint64_t(address)<uint64_t(r.first)+r.second && uint64_t(r.first)<uint64_t(address)+length) return nullptr;
    return MOCK_RAM+address;
}

// Pull in the REAL serializers (they are file-static, so include the translation unit directly).
#include "ui_introspect.cpp"

// --- mock-RAM writers (big-endian, matching ReadMacInt*) ---
static void w8 (uint32 a, uint8  v) { MOCK_RAM[a] = v; }
static void w16(uint32 a, uint16 v) { MOCK_RAM[a] = (uint8)(v >> 8); MOCK_RAM[a+1] = (uint8)v; }
static void w32(uint32 a, uint32 v) {
    MOCK_RAM[a]   = (uint8)(v >> 24); MOCK_RAM[a+1] = (uint8)(v >> 16);
    MOCK_RAM[a+2] = (uint8)(v >> 8);  MOCK_RAM[a+3] = (uint8)v;
}
static void wpstr(uint32 a, const char *s) {            // Pascal string: len byte + chars
    size_t n = strlen(s); MOCK_RAM[a] = (uint8)n; memcpy(MOCK_RAM + a + 1, s, n);
}
static void wrect(uint32 a, int16 top, int16 left, int16 bottom, int16 right) {
    w16(a, (uint16)top); w16(a+2, (uint16)left); w16(a+4, (uint16)bottom); w16(a+6, (uint16)right);
}
// A Region = handle -> master ptr -> {size, bbox(top,left,bottom,right)}.
static void wregion(uint32 handle, uint32 master, int16 t, int16 l, int16 b, int16 r) {
    w32(handle, master);
    w16(master, 10);                 // rgnSize (unused by the reader)
    wrect(master + 2, t, l, b, r);   // rgnBBox
}

// #1046: write one DITL item at `p` (leading handle field + rect + type + data bytes); returns the
// address of the NEXT item, exactly mirroring the real parser's advance so a whole dialog's items
// can be authored as a straight-line sequence without hand-computing offsets.
static uint32 write_ditl_item(uint32 p, uint32 leadingField, int16 top, int16 left, int16 bottom,
                              int16 right, int type, bool disabled, const char *data) {
    w32(p + 0, leadingField);
    wrect(p + 4, top, left, bottom, right);
    uint8 dlen = data ? (uint8)strlen(data) : 0;
    w8(p + 12, (uint8)(type | (disabled ? 0x80 : 0)));
    w8(p + 13, dlen);
    if (dlen) memcpy(MOCK_RAM + p + 14, data, dlen);
    return p + 14 + dlen + (dlen & 1);
}

// #1046: build a ControlRecord at `cr` and point the Handle cell at `handleCell` to it. Returns
// `handleCell`, the value a DITL item's leading field (or a controlList entry) stores.
static uint32 make_control(uint32 handleCell, uint32 cr, uint32 owner, int16 top, int16 left,
                           int16 bottom, int16 right, uint8 vis, uint8 hilite, int16 value,
                           int16 min_, int16 max_, const char *title) {
    w32(handleCell, cr);
    w32(cr + 0x04, owner);
    wrect(cr + 0x08, top, left, bottom, right);
    w8(cr + 0x10, vis);
    w8(cr + 0x11, hilite);
    w16(cr + 0x12, (uint16)value);
    w16(cr + 0x14, (uint16)min_);
    w16(cr + 0x16, (uint16)max_);
    if (title) wpstr(cr + 0x28, title); else w8(cr + 0x28, 0);
    return handleCell;
}

static int failures = 0;
static void check(bool ok, const char *what) {
    if (!ok) { printf("FAIL: %s\n", what); failures++; }
}
static bool has(const std::string &j, const char *sub) { return j.find(sub) != std::string::npos; }

static unsigned census_calls = 0;
static std::string census_dir;
static std::string fake_census(const std::string &nonce) {
    ++census_calls;
    // Simulate a fresh request arriving during nested guest execution. The
    // outer service must retain its own payload and not recursively consume it.
    write_atomic(census_dir, "ns_ui.req", "{\"nonce\":\"nested\",\"processes\":\"census-v1\"}");
    ui_introspect_service(fake_census);
    return "{\"nonce\":\"" + nonce + "\",\"complete\":false,\"status\":\"PARTIAL\"}";
}

static unsigned foreground_calls = 0;
static bool foreground_background = false, foreground_replace = false, foreground_late = false;
static bool foreground_work_after = false;
static ns_ui_foreground::Capture fake_foreground(const ns_ui_foreground::Serializer &serialize) {
    ++foreground_calls;
    ns_ui_foreground::Capture c;
    c.state = foreground_background ? ns_ui_foreground::State::defer : ns_ui_foreground::State::qualified;
    c.reason = foreground_background ? "background-context" : "stable-foreground";
    if (!foreground_background) c.snapshot = serialize();
    if (foreground_work_after)
        ns_wp3_phase::compare(NS_CT_FORGE_COPY_IPL_DEC, 0x5000, 0x1070, 0x2070, 1, 1);
    if (foreground_late) usleep(2600000);
    if (foreground_replace)
        write_atomic(census_dir, "ns_ui.req", "{\"nonce\":\"replacement\",\"ownership\":\"foreground-v1\"}");
    ui_introspect_service(nullptr, fake_foreground); // nested service must not re-enter
    return c;
}

int main() {
    RAMSize = 0x100000;                          // 1 MB mock RAM; valid ptrs in [0x100, RAMSize)
    std::vector<uint8> ram(RAMSize, 0);
    MOCK_RAM = ram.data();

    // --- low-mem globals ---
    w16(0x015A, 0x0904);                         // SysVersion -> "9.0.4"
    w16(0x0AF0, 0x0000);                         // DSErrCode before a system error
    w16(0x0DA0, 0xcccc); w16(0x0DA2, 0xcccc); w16(0x0DA4, 0xffff); // HiliteRGB lavender
    w32(0x016A, 12345);                          // Ticks
    wrect(0x0834, 0, 0, 600, 800);               // CrsrPin (screen Rect) -> 800x600
    w32(0x08A4, 0);                              // MainDevice nil -> depth 0 (exercises the nil-guard)
    w16(0x0BAA, 20);                             // MBarHeight
    w32(0x09D6, 0x2000);                         // WindowList -> window #1

    // === Menu bar (MenuList $0A1C): apple menu + File menu (New=N, Open=O) ===
    w32(0x0A1C, 0x5000);                         // MenuList handle
    w32(0x5000, 0x5010);                         //  -> MenuList ptr
    w16(0x5010, 12);                             // lastMenu = numMenus(2) * 6
    w32(0x5016, 0x5100);                         // menu[0] entry: MenuHandle (apple)
    w16(0x501A, 10);                             // MenuBarMenu.menuLeft
    w32(0x501C, 0x5200);                         // menu[1] entry: MenuHandle (File)
    w16(0x5020, 50);
    // apple MenuInfo @0x5110: id 1, all-enabled, title = single 0x14 (apple-logo)
    w32(0x5100, 0x5110);
    w16(0x5110 + 0x00, 1);                       // menuID
    w16(0x5110 + 0x02, 90); w16(0x5110 + 0x04, 40);
    w32(0x5110 + 0x0A, 0xFFFFFFFF);              // enableFlags (menu + items)
    w8 (0x5110 + 0x0E, 1); w8(0x5110 + 0x0F, 0x14);    // title Str255 = {0x14} -> isApple
    wpstr(0x5120, "About");                      //   item 1 "About" (p = mi+0x0F+titleLen = 0x5120)
    w32(0x5126, 0);                              //   trailer (no cmd key)
    w8 (0x512A, 0);                              //   zero-length item = end of menu
    // File MenuInfo @0x5210: id 2, all-enabled, title "File"
    w32(0x5200, 0x5210);
    w16(0x5210 + 0x00, 2);
    w16(0x5210 + 0x02, 120); w16(0x5210 + 0x04, 60);
    w32(0x5210 + 0x0A, 0xFFFFFFFF);
    wpstr(0x5210 + 0x0E, "File");                // title (len 4) -> items start at 0x5223
    wpstr(0x5223, "New");  w8(0x5228, 'N');      //   item 1 "New", trailer cmdChar 'N'  (tr[1]@p+1+ilen+1)
    wpstr(0x522B, "Open"); w8(0x5231, 'O');      //   item 2 "Open", trailer cmdChar 'O'
    w8 (0x5234, 0);                              //   end of menu

    // === Window #1: NON-DIALOG (documentKind) with a controlList of 4 controls ===
    const uint32 W1 = 0x2000;
    w16(W1 + 0x6C, 8);                           // windowKind = 8 (documentKind, non-dialog)
    w8 (W1 + 0x6E, 1);                           // visible
    w8 (W1 + 0x6F, 1);                           // hilited (active)
    w32(W1 + 0x72, 0x2200);                      // strucRgn handle
    w32(W1 + 0x76, 0x2300);                      // contRgn handle (origin for globalizing controls)
    w32(W1 + 0x86, 0x2400);                      // titleHandle
    w32(W1 + 0x8C, 0x2E00);                      // controlList (ControlHandle, head of chain)
    w32(W1 + 0x90, 0x4000);                      // nextWindow -> window #2
    wregion(0x2200, 0x2210, 36, 6, 404, 604);    // struct bounds
    wregion(0x2300, 0x2310, 40, 10, 400, 600);   // content bounds -> ox=10, oy=40
    w32(0x2400, 0x2410); wpstr(0x2410, "Installer");   // title

    // control #0 (#1155 F4): a HIDDEN duplicate of "Continue", first in the chain. Pre-#1046 the
    // degenerate-rect guard (`rr > 8192`) dropped every +16384 control from this list, so a
    // find-by-text could only ever match the real one. #1046 deliberately widened that bound to
    // 0x7fff so hidden controls ARE emitted (with hidden:true) -- which means any consumer that
    // matches on text alone now hits this decoy FIRST and clicks a coordinate 16384px off-screen.
    // local (100,16584,120,16664) -> global (140,16594,160,16674).
    w32(0x2E00, 0x2E10);                         // ControlHandle -> ControlRecord
    w32(0x2E10 + 0x00, 0x2F00);                  // nextControl -> the real Continue
    w32(0x2E10 + 0x04, W1);                      // contrlOwner (correct -- this is a real control)
    wrect(0x2E10 + 0x08, 100, 16584, 120, 16664);
    w8 (0x2E10 + 0x10, 1);                       // contrlVis = 1 (visible flag set; the +16384 hides it)
    w8 (0x2E10 + 0x11, 0);                       // contrlHilite = 0 (NOT dimmed -- `enabled` stays true)
    w16(0x2E10 + 0x12, 0);
    w16(0x2E10 + 0x14, 0); w16(0x2E10 + 0x16, 1);
    wpstr(0x2E10 + 0x28, "Continue");            // SAME title as the real button -- the decoy

    // control #1: "Continue" button, active. local rect (100,200,120,280) -> global (140,210,160,290)
    w32(0x2F00, 0x3000);                         // ControlHandle -> ControlRecord
    w32(0x3000 + 0x00, 0x2F10);                  // nextControl -> control #2
    w32(0x3000 + 0x04, W1);                      // contrlOwner -- #1046: must equal the walked window
    wrect(0x3000 + 0x08, 100, 200, 120, 280);    // contrlRect (local)
    w8 (0x3000 + 0x10, 1);                       // contrlVis = 1 (visible)
    w8 (0x3000 + 0x11, 0);                       // contrlHilite = 0 (active)
    w16(0x3000 + 0x12, 0);                       // contrlValue
    w16(0x3000 + 0x14, 0); w16(0x3000 + 0x16, 1); // contrlMin/Max
    wpstr(0x3000 + 0x28, "Continue");            // contrlTitle

    // control #2: DEGENERATE rect (zero size) -> must be SKIPPED. Distinctive title/value must NOT leak.
    w32(0x2F10, 0x3100);
    w32(0x3100 + 0x00, 0x2F20);                  // nextControl -> control #3
    w32(0x3100 + 0x04, W1);                      // owner correct -- only the rect is bad
    wrect(0x3100 + 0x08, 0, 0, 0, 0);            // degenerate
    w8 (0x3100 + 0x11, 0);
    w16(0x3100 + 0x12, 999);
    wpstr(0x3100 + 0x28, "SKIPME");

    // control #3: dimmed, untitled. local (200,200,220,260) -> global (240,210,260,270); hilite 255.
    w32(0x2F20, 0x3200);
    w32(0x3200 + 0x00, 0);                       // nextControl = 0 (end of chain)
    w32(0x3200 + 0x04, W1);                      // contrlOwner
    wrect(0x3200 + 0x08, 200, 200, 220, 260);
    w8 (0x3200 + 0x10, 1);                       // contrlVis = 1 (visible, but dimmed via hilite below)
    w8 (0x3200 + 0x11, 255);                     // contrlHilite = 255 (dimmed -> enabled:false)
    w16(0x3200 + 0x12, 7);                       // contrlValue
    w8 (0x3200 + 0x28, 0);                       // empty title -> type "control"

    // === Window #2: DIALOG with inline and live ControlRecord title cases ===
    const uint32 W2 = 0x4000;
    w16(W2 + 0x6C, 2);                           // windowKind = 2 (dialogKind)
    w8 (W2 + 0x6E, 1);                           // visible
    w8 (W2 + 0x6F, 0);                           // not active
    w8 (W2 + 0x7E, 1);                           // windowDefProc variant high byte = 1 -> modal
    w32(W2 + 0x72, 0x4200);                      // strucRgn
    w32(W2 + 0x76, 0x4300);                      // contRgn -> ox=20, oy=60
    w32(W2 + 0x86, 0x4400);                      // titleHandle
    w32(W2 + 0x98, 0x73706564);                  // refCon = 'sped'
    w16(W2 + 0xA8, 1);                           // aDefItem = 1
    w32(W2 + 0x9C, 0x4500);                      // dlgItems handle (DITL)
    w32(W2 + 0x90, 0x6000);                      // nextWindow -> W3 (#1046 live-state fixture)
    wregion(0x4200, 0x4210, 56, 16, 240, 420);
    wregion(0x4300, 0x4310, 60, 20, 236, 416);   // content -> ox=20, oy=60
    w32(0x4400, 0x4410); wpstr(0x4410, "Save");  // dialog title

    // DITL item: 4-byte handle + Rect(8) + type byte + len byte + data, padded to even size.
    w32(0x4500, 0x4510);                         // DITL handle -> DITL data
    w16(0x4510, 0);                              // itemCount - 1 = 0 (1 item)
    uint32 it = 0x4512;
    w32(it + 0, 0);                              // item ControlHandle (nil -> no control-state fields)
    wrect(it + 4, 100, 30, 120, 110);            // item rect (local) -> global (160,50,180,130)
    w8 (it + 12, 4);                             // type = 4 (button), enable bit clear -> enabled
    w8 (it + 13, 2);                             // data length
    MOCK_RAM[it + 14] = 'O'; MOCK_RAM[it + 15] = 'K';   // "OK"

    // === ParamText DAStrings ($0AA0): ^0 resolves to a Str255 containing a literal CR (proves CR is
    // accepted, not treated as a junk control byte); ^1 stays nil (proves the nil-placeholder rule). ===
    w32(0x0AA0 + 0 * 4, 0x9000);
    w32(0x9000, 0x9010);
    wpstr(0x9010, "A\rB");
    w32(0x0AA0 + 1 * 4, 0);                      // ^1: no live string -> literal placeholder retained

    // === Window #3: DIALOG exercising every #1046 live-state path in one fixture ===
    const uint32 W3 = 0x6000;
    w16(W3 + 0x6C, 2);                           // dialogKind
    w8 (W3 + 0x6E, 1);                           // visible
    w8 (W3 + 0x6F, 0);
    w8 (W3 + 0x7E, 1);                           // modal variant
    w32(W3 + 0x72, 0x6210);                      // strucRgn
    w32(W3 + 0x76, 0x6230);                      // contRgn -> ox=20, oy=60
    w32(W3 + 0x86, 0x6250);
    w32(W3 + 0x98, 0);                           // refCon
    w16(W3 + 0xA8, 1);                           // aDefItem = 1 (item 1 = the live OK button)
    w32(W3 + 0x9C, 0x6300);                      // dlgItems handle -> DITL data
    w32(W3 + 0x90, 0x8000);                      // nextWindow -> W4 (#1155 truncation fixture)
    w32(W3 + 0xA0, 0x6500);                      // textH (TEHandle) -> TERecord at 0x6510
    w16(W3 + 0xA4, 7);                           // editField -> item index 8 (0-based 7) is focused
    wregion(0x6210, 0x6220, 56, 16, 460, 520);
    wregion(0x6230, 0x6240, 60, 20, 456, 516);   // content -> ox=20, oy=60
    w32(0x6250, 0x6260); wpstr(0x6260, "W3");

    w32(0x6500, 0x6510);                         // TEHandle -> TERecord
    w16(0x6510 + 0x3c, 5);                       // teLength = 5 ("hello")
    w32(0x6510 + 0x3e, 0x6600);                  // hText -> text Handle
    w32(0x6600, 0x6610);
    memcpy(MOCK_RAM + 0x6610, "hello", 5);       // raw text bytes (not a Pascal string)

    w32(0x6300, 0x6310);                         // dlgItems handle -> DITL data
    w16(0x6310, 13);                             // itemCount - 1 = 13 (14 items)
    uint32 q = 0x6312;
    // i1 "OK": live ControlRecord rect is exactly +5 in every coordinate vs the authored DITL rect --
    // proves `rect`/`text` prefer the LIVE source while `authored` retains the original template.
    q = write_ditl_item(q, make_control(0x7000, 0x7010, W3, 105, 35, 125, 115, 1, 0, 0, 0, 1, "OK-Live"),
                        100, 30, 120, 110, 4, false, "OK");
    // i2 "Hidden": HideDialogItem's +16384 convention shifts BOTH the authored DITL rect and the live
    // ControlRecord rect's left/right identically (matches the captured Setup Assistant fixture).
    q = write_ditl_item(q, make_control(0x7100, 0x7110, W3, 100, 16414, 120, 16494, 1, 0, 0, 0, 1, "Hidden-Live"),
                        100, 16414, 120, 16494, 4, false, "Hidden");
    // i3 "Invisible": normal (unshifted) coordinates, but the LIVE ControlRecord's contrlVis is 0 --
    // hidden via visibility, not the +16384 convention.
    q = write_ditl_item(q, make_control(0x7200, 0x7210, W3, 200, 30, 220, 110, 0, 0, 0, 0, 1, "Invisible-Live"),
                        200, 30, 220, 110, 4, false, "Invisible");
    // i4 "Mismatch": a fully valid ControlRecord, but contrlOwner is W1 (a real but WRONG window) --
    // must report suspect/owner-mismatch and fall back to the AUTHORED rect/text, never "ShouldNotShow".
    q = write_ditl_item(q, make_control(0x7300, 0x7310, W1, 300, 30, 320, 110, 1, 0, 0, 0, 1, "ShouldNotShow"),
                        300, 30, 320, 110, 4, false, "Mismatch");
    // i5 "WildBtn": a non-nil ControlHandle pointing OUTSIDE mock RAM (RAMSize=0x100000) -- must not
    // crash and must report unavailable/wild-handle, falling back to authored.
    q = write_ditl_item(q, 0x00200000, 400, 30, 420, 110, 4, false, "WildBtn");
    // i6: staticText with ParamText placeholders -- ^0 resolves (with an embedded CR), ^1 stays nil.
    q = write_ditl_item(q, 0, 440, 30, 460, 300, 8, false, "^0 items, ^1 remain.");
    // i7: staticText with NO placeholders -- there is no live source for plain template text.
    q = write_ditl_item(q, 0, 470, 30, 490, 300, 8, false, "Just plain text.");
    // i8: editText, FOCUSED (DialogRecord.editField == 7, this item's 0-based index) -- live text
    // comes from the TERecord ("hello"), not the (empty) authored default.
    q = write_ditl_item(q, 0, 500, 30, 520, 300, 16, false, "");
    // i9: editText, NOT focused (editField points at i8 instead) -- confidently "not-focused".
    q = write_ditl_item(q, 0, 530, 30, 550, 300, 16, false, "");
    // i10 "SaveDoc" (#1155 F7): a live ControlRecord whose RECT is perfectly sane but whose
    // contrlTitle contains a control byte (a junk/torn read of the title bytes only). The rect
    // must still be taken live; the TEXT must fall back to the authored DITL name, because
    // reporting "" here silently removes the item from every find_item(text=...) lookup that
    // matched it pre-#1046. local (150,300,170,380) -> global (320,210,400,230).
    q = write_ditl_item(q, make_control(0x7400, 0x7410, W3, 150, 300, 170, 380, 1, 0, 0, 0, 1, "OKxBad"),
                        150, 300, 170, 380, 4, false, "SaveDoc");
    MOCK_RAM[0x7410 + 0x28 + 1 + 2] = 0x01;      // poke a control byte INTO the title ("OK\x01Bad")
    // i11/i12: resource-control authored bytes are not text. Their instantiated ControlRecords do
    // carry the current labels needed by the #1149 VM panel, so preserve those bounded live titles.
    q = write_ditl_item(q, make_control(0x7500, 0x7510, W3, 180, 300, 200, 380, 1, 0, 1, 0, 1, "On"),
                        180, 300, 200, 380, 7, false, "x");
    q = write_ditl_item(q, make_control(0x7600, 0x7610, W3, 210, 300, 230, 380, 1, 0, 0, 0, 1, "Off"),
                        210, 300, 230, 380, 7, false, "y");
    // i13: standard Classic popup. ControlRecord.contrlData -> PopupPrivateData {MenuHandle,mID};
    // contrlValue selects item 2, whose live MenuInfo label exactly matches contrlTitle.
    q = write_ditl_item(q, make_control(0x7700, 0x7710, W3, 240, 300, 260, 450, 1, 0, 2, 1, 3,
                                      "FileMappingProbe"),
                        240, 300, 260, 450, 7, false, "p");
    w32(0x7710 + 0x1C, 0x7800);                  // contrlData = PopupPrivateDataHandle
    w32(0x7800, 0x7810);                         // private-data master pointer
    w32(0x7810 + 0, 0x7900);                     // mHandle
    w16(0x7810 + 4, 42);                         // mID
    w32(0x7900, 0x7910);                         // MenuHandle -> MenuInfo
    w16(0x7910 + 0x00, 42);                      // authenticated MenuInfo.menuID
    w16(0x7910 + 0x02, 180); w16(0x7910 + 0x04, 55);
    w32(0x7910 + 0x0A, 0x0000000B);              // menu + items 1 and 3 enabled; item 2 disabled
    wpstr(0x7910 + 0x0E, "Volumes");
    uint32 pp = 0x7910 + 0x0F + 7;
    wpstr(pp, "Mac OS 9.2.1"); pp += 1 + 12 + 4;
    wpstr(pp, "FileMappingProbe"); pp += 1 + 16 + 4;
    wpstr(pp, "Scratch"); pp += 1 + 7 + 4;
    w8(pp, 0);

    // i14: pointer chain is readable but mID disagrees with MenuInfo.id. It must remain a generic
    // control and disclose an unavailable popup reason, never serialize the tempting menu bytes.
    q = write_ditl_item(q, make_control(0x7A00, 0x7A10, W3, 270, 300, 290, 450, 1, 0, 1, 1, 1,
                                      "Decoy"),
                        270, 300, 290, 450, 7, false, "d");
    w32(0x7A10 + 0x1C, 0x7B00); w32(0x7B00, 0x7B10);
    w32(0x7B10 + 0, 0x7900); w16(0x7B10 + 4, 99); // MenuInfo.id remains 42
    (void)q;

    // === Window #4 (#1155 F6): DIALOG with one FOCUSED editText whose TERecord is longer than the
    // 1024-byte read cap. The emitted text is necessarily truncated; the point of the fixture is
    // that the consumer must be able to TELL, exactly as the ParamText path already signals with
    // `complete:false`. Without that flag a 1024-char prefix is indistinguishable from the whole
    // field, and an equality assertion on it silently compares the wrong thing. ===
    const uint32 W4 = 0x8000;
    w16(W4 + 0x6C, 2);                           // dialogKind
    w8 (W4 + 0x6E, 1);                           // visible
    w8 (W4 + 0x6F, 0);
    w8 (W4 + 0x7E, 1);                           // modal variant
    w32(W4 + 0x72, 0x8210);                      // strucRgn
    w32(W4 + 0x76, 0x8230);                      // contRgn -> ox=20, oy=60
    w32(W4 + 0x86, 0x8250);
    w32(W4 + 0x98, 0);                           // refCon
    w16(W4 + 0xA8, 0);                           // aDefItem = 0 (no default)
    w32(W4 + 0x9C, 0x8300);                      // dlgItems handle
    w32(W4 + 0x90, 0);                           // nextWindow = 0 (end of list)
    w32(W4 + 0xA0, 0x8500);                      // textH (TEHandle)
    w16(W4 + 0xA4, 0);                           // editField -> item index 1 (0-based 0) is focused
    wregion(0x8210, 0x8220, 56, 16, 240, 420);
    wregion(0x8230, 0x8240, 60, 20, 236, 416);   // content -> ox=20, oy=60
    w32(0x8250, 0x8260); wpstr(0x8260, "W4");

    w32(0x8500, 0x8510);                         // TEHandle -> TERecord
    w16(0x8510 + 0x3c, 2000);                    // teLength = 2000 -- ABOVE the 1024 read cap
    w32(0x8510 + 0x3e, 0x8600);                  // hText -> text Handle
    w32(0x8600, 0xA000);
    memset(MOCK_RAM + 0xA000, 'z', 2000);        // 2000 raw 'z' bytes (not a Pascal string)

    w32(0x8300, 0x8310);                         // dlgItems handle -> DITL data
    w16(0x8310, 0);                              // itemCount - 1 = 0 (1 item)
    write_ditl_item(0x8312, 0, 100, 30, 120, 300, 16, false, "");

    // --- run the real serializer ---
    std::string j = serialize_snapshot("testnonce");
    printf("--- snapshot JSON ---\n%s\n---------------------\n", j.c_str());

    // header / structure
    check(has(j, "\"nonce\":\"testnonce\""), "nonce echoed");
    check(has(j, "\"sysVersion\":\"9.0.4\""), "sysVersion decoded");
    check(has(j, "\"dserrCode\":{\"address\":\"0x00000af0\",\"source\":\"typed guest READ2\","
                 "\"view\":\"guest-low-memory\",\"status\":\"readable\",\"valueHex\":\"0000\"}"),
          "DSErrCode zero is a readable sample with explicit source and view");
    check(has(j, "\"hiliteRGB\":{\"address\":\"0x00000da0\",\"source\":\"copied guest READ6\","
                 "\"view\":\"guest-low-memory\",\"status\":\"readable\",\"valueHex\":\"ccccccccffff\"}"),
          "HiliteRGB is the six copied bytes at $0DA0, R,G,B in guest byte order");
    check(has(j, "\"screen\":{\"width\":800,\"height\":600"), "screen size from CrsrPin");

    // Window #1: non-dialog, controls surfaced as items (THE control-list branch)
    check(has(j, "\"title\":\"Installer\""), "window 1 title");
    check(has(j, "\"isDialog\":false"), "window 1 is non-dialog");
    // Continue button: type, globalized rect, active, titled
    check(has(j, "\"type\":\"button\""), "control-list emits a button");
    check(has(j, "\"text\":\"Continue\""), "control title 'Continue' surfaced");
    check(has(j, "\"rect\":{\"left\":210,\"top\":140,\"right\":290,\"bottom\":160}"),
          "control rect globalized via content origin");
    check(has(j, "\"enabled\":true,\"value\":0,\"hilite\":0,\"text\":\"Continue\""),
          "Continue active+enabled");
    // dimmed untitled control: type control, enabled:false, value/hilite preserved, no text
    check(has(j, "\"type\":\"control\""), "untitled control typed 'control'");
    check(has(j, "\"enabled\":false,\"value\":7,\"hilite\":255"), "dimmed control enabled:false");
    // degenerate control skipped: its distinctive payload must not appear
    check(!has(j, "SKIPME"), "degenerate-rect control skipped (title not leaked)");
    check(!has(j, "\"value\":999"), "degenerate-rect control skipped (value not leaked)");

    // Window #2: dialog, DITL items + dialog metadata
    check(has(j, "\"isDialog\":true"), "window 2 is dialog");
    check(has(j, "\"modality\":\"modal\""), "dialog modality from variant");
    check(has(j, "\"refCon\":1936745828"), "dialog refCon ('sped' = 0x73706564)");
    check(has(j, "\"defaultItem\":1"), "dialog defaultItem");
    check(has(j, "\"text\":\"OK\""), "DITL button text");
    check(has(j, "\"rect\":{\"left\":50,\"top\":160,\"right\":130,\"bottom\":180}"),
          "DITL item rect globalized");
    check(has(j, "\"default\":true"), "DITL default item flagged");
    // Window #3 (#1046): live ControlRecord/ParamText/TERecord state -----------------------------
    //
    // i1 "OK": live ControlRecord rect is +5 in every coordinate vs the authored DITL rect --
    // `rect`/`text` must prefer LIVE while `authored` retains the original template untouched.
    check(has(j, "\"rect\":{\"left\":55,\"top\":165,\"right\":135,\"bottom\":185}"),
          "i1: top-level rect is the LIVE ControlRecord rect (+5), not authored");
    check(has(j, "\"authored\":{\"rect\":{\"left\":50,\"top\":160,\"right\":130,\"bottom\":180},"
                "\"enabled\":true,\"text\":\"OK\"}"),
          "i1: authored block retains the original DITL rect/text");
    check(has(j, "\"text\":\"OK-Live\""), "i1: text prefers the live ControlRecord title");
    check(has(j, "\"rectSource\":\"ControlRecord\",\"textSource\":\"ControlRecord\",\"liveState\":\"live\""),
          "i1: sources + liveState for a fully live control");
    check(has(j, "\"actionable\":true"), "i1: onscreen+enabled+live default button is actionable");

    // i2 "Hidden": the +16384 HideDialogItem convention on BOTH authored and live rects.
    check(has(j, "\"authored\":{\"rect\":{\"left\":16434,\"top\":160,\"right\":16514,\"bottom\":180}"),
          "i2: authored rect carries the +16384 shift");
    check(has(j, "\"live\":{\"source\":\"ControlRecord\",\"rect\":{\"left\":16434"),
          "i2: live rect ALSO carries the +16384 shift (crect agrees, per docs/UI-INTROSPECTION.md)");
    check(has(j, "\"text\":\"Hidden-Live\",\"value\":0,\"hilite\":0"), "i2: live+hilite=0 (hidden, not dimmed)");
    check(has(j, "\"hidden\":true,\"onScreen\":false,\"actionable\":false"),
          "i2: +16384 alone makes it hidden, off-screen, and not actionable");

    // i3 "Invisible": normal coordinates, but contrlVis=0 -- hidden via visibility, not the shift.
    check(has(j, "\"live\":{\"source\":\"ControlRecord\",\"rect\":{\"left\":50,\"top\":260,"
                "\"right\":130,\"bottom\":280},\"visible\":false"),
          "i3: live.visible=false with an unshifted rect");
    check(has(j, "\"text\":\"Invisible-Live\""), "i3: text still resolves live even though hidden");

    // i4 "Mismatch": a valid-looking ControlRecord owned by the WRONG window -- suspect, and the
    // live-only control title ("ShouldNotShow") must never leak into the output.
    check(has(j, "\"text\":\"Mismatch\",\"authored\":{\"rect\":{\"left\":50,\"top\":360,"
                "\"right\":130,\"bottom\":380},\"enabled\":true,\"text\":\"Mismatch\"},"
                "\"rectSource\":\"DITL\",\"textSource\":\"DITL\",\"liveState\":\"suspect\","
                "\"liveReason\":\"owner-mismatch\""),
          "i4: owner-mismatch falls back to authored rect+text, tagged suspect");
    check(!has(j, "ShouldNotShow"), "i4: the wrong-owner control's live title never leaks");

    // i5 "WildBtn": a non-nil ControlHandle pointing outside RAM -- must not crash and must fall
    // back to authored, tagged suspect/wild-handle (this IS the "nil/wild handle no crash" case).
    check(has(j, "\"text\":\"WildBtn\",\"authored\":{\"rect\":{\"left\":50,\"top\":460,"
                "\"right\":130,\"bottom\":480},\"enabled\":true,\"text\":\"WildBtn\"},"
                "\"rectSource\":\"DITL\",\"textSource\":\"DITL\",\"liveState\":\"suspect\","
                "\"liveReason\":\"wild-handle\""),
          "i5: a wild ControlHandle is refused (no crash), falls back to authored");

    // i6: ParamText -- ^0 resolves (with an embedded, ALLOWED carriage return), ^1 stays nil.
    check(has(j, "\"text\":\"A\\rB items, ^1 remain.\""),
          "i6: ^0 substituted (CR preserved), ^1 left as a literal placeholder");
    check(has(j, "\"authored\":{\"rect\":{\"left\":50,\"top\":500,\"right\":320,\"bottom\":520},"
                "\"enabled\":true,\"text\":\"^0 items, ^1 remain.\"}"),
          "i6: authored keeps the unexpanded ^0/^1 template");
    // #1155 F1: DAStrings ($0AA0) is a GLOBAL, not a per-window record. A background dialog drawn
    // under an EARLIER ParamText call reports today's strings, not the pixels on screen -- a
    // plausible-but-unconfirmable value. It must therefore never be labelled `live` unqualified;
    // the source and liveState both name the global scope, and a reason states the caveat.
    check(has(j, "\"textSource\":\"ParamText(global)\",\"liveState\":\"global\","
                "\"liveReason\":\"paramtext-global-not-window-scoped\""),
          "i6: ParamText is source-labelled global, not unqualified 'live'");
    check(has(j, "\"live\":{\"source\":\"ParamText(global)\",\"text\":\"A\\rB items, ^1 remain.\","
                "\"params\":[0],\"complete\":false"),
          "i6: live.params names only the resolved index; complete=false (^1 unresolved)");

    // i7: staticText with no ^N placeholders at all -- there is no live source for plain text.
    check(has(j, "\"text\":\"Just plain text.\",\"authored\":{\"rect\":{\"left\":50,\"top\":530,"
                "\"right\":320,\"bottom\":550},\"enabled\":true,\"text\":\"Just plain text.\"},"
                "\"rectSource\":\"DITL\",\"textSource\":\"DITL\",\"liveState\":\"unavailable\","
                "\"liveReason\":\"no-length-source\""),
          "i7: plain static text has no live source (no-length-source); the exact adjacency above "
          "also proves hasParams was NOT emitted (it would sit between text and authored)");

    // i8/i9: editText focus. DialogRecord.editField names item i8 (0-based 7) as focused.
    check(has(j, "\"text\":\"hello\",\"authored\":{\"rect\":{\"left\":50,\"top\":560,"
                "\"right\":320,\"bottom\":580},\"enabled\":true,\"text\":\"\"},"
                "\"rectSource\":\"DITL\",\"textSource\":\"TERecord\",\"liveState\":\"live\""),
          "i8: the FOCUSED edit field reads its live TERecord text, not the (empty) authored default");
    check(has(j, "\"live\":{\"source\":\"TERecord\",\"text\":\"hello\",\"focused\":true,\"length\":5,"
                "\"complete\":true}"),
          "i8: live TERecord block reports focused=true, the real length, and complete=true");
    check(has(j, "\"rect\":{\"left\":50,\"top\":590,\"right\":320,\"bottom\":610},\"enabled\":true,"
                "\"text\":\"\",\"authored\":{\"rect\":{\"left\":50,\"top\":590,\"right\":320,"
                "\"bottom\":610},\"enabled\":true,\"text\":\"\"},\"rectSource\":\"DITL\","
                "\"textSource\":\"DITL\",\"liveState\":\"unavailable\",\"liveReason\":\"not-focused\""),
          "i9: a DIFFERENT focused item confidently reports not-focused, not a read failure");

    // === #1155: `actionable` must be TRI-STATE ------------------------------------------------
    //
    // The red team's unifying finding. `actionable:false` was emitted for two categorically
    // different states: a POSITIVE determination from a confident live read (hidden / dimmed /
    // off-screen / invisible window) and NO determination at all (the item type has no live
    // source, or the ControlRecord read failed). `click_item` refuses on `actionable is False`
    // and cannot tell them apart, so on a REBUILT binary every editText/staticText click and
    // every nil-or-suspect-handle button click started refusing -- call sites that worked fine
    // pre-#1046. It read as "legacy behaviour unchanged" only because a LEGACY snapshot omits
    // the key entirely (None), which is the one case the PR actually tested.
    //
    // The contract, both directions: never silently actionable, and never silently NON-actionable.
    // `true`/`false` are claims and require a confident live read; `null` means "not determined",
    // and a consumer must fall back to whatever it did before #1046.

    // No determination -- the item type simply has no live source to consult.
    check(has(j, "\"liveReason\":\"no-length-source\",\"hidden\":false,\"onScreen\":true,\"actionable\":null"),
          "#1155: plain staticText (no live source) is actionable:null, not false");
    check(has(j, "\"liveReason\":\"not-focused\",\"hidden\":false,\"onScreen\":true,\"actionable\":null"),
          "#1155: an unfocused editText is actionable:null, not false");
    check(has(j, "\"live\":{\"source\":\"TERecord\",\"text\":\"hello\",\"focused\":true,\"length\":5,"
                "\"complete\":true},\"hidden\":false,\"onScreen\":true,\"actionable\":null"),
          "#1155: even a fully live editText is actionable:null -- 'actionable' is a CONTROL claim, "
          "and an edit field's clickability is not something this read can determine");

    // No determination -- the ControlRecord read itself failed. Pre-#1046 these clicked the
    // authored rect fine; refusing here is the regression the red team found in scenario.py.
    check(has(j, "\"liveReason\":\"nil-handle\",\"hidden\":false,\"onScreen\":true,\"actionable\":null"),
          "#1155: a DITL button with a nil ControlHandle is actionable:null (this is the COMMON "
          "case -- the Dialog Manager has not instantiated the control yet)");
    check(has(j, "\"liveState\":\"suspect\",\"liveReason\":\"owner-mismatch\",\"hidden\":false,"
                "\"onScreen\":true,\"actionable\":null"),
          "#1155: an owner-mismatched (suspect) read is actionable:null, not a refusal");
    check(has(j, "\"liveState\":\"suspect\",\"liveReason\":\"wild-handle\",\"hidden\":false,"
                "\"onScreen\":true,\"actionable\":null"),
          "#1155: a wild-handle (suspect) read is actionable:null, not a refusal");

    // POSITIVE determinations are unchanged -- these are real claims and must stay boolean.
    check(has(j, "\"title\":\"OK-Live\"},\"hidden\":false,\"onScreen\":true,\"actionable\":true"),
          "#1155: a confident live read of an on-screen enabled control still says actionable:true");
    check(has(j, "\"title\":\"Hidden-Live\"},\"hidden\":true,\"onScreen\":false,\"actionable\":false"),
          "#1155: a confident live read of a +16384 control still REFUSES (actionable:false)");
    check(has(j, "\"title\":\"Invisible-Live\"},\"hidden\":true,\"onScreen\":true,\"actionable\":false"),
          "#1155: a confident live read of contrlVis=0 still REFUSES (actionable:false)");

    // === #1155 F7: an unreadable contrlTitle must not erase the item's name -------------------
    //
    // read_control_live computed an `ok` flag for the title bytes and then DISCARDED it, marking
    // the record valid with an empty title. The rect is still trustworthy (it passed the sanity
    // check) -- only the title bytes were junk -- so the fix keeps the LIVE rect and falls back to
    // the AUTHORED text, rather than reporting "" and silently deleting the item from every
    // find_item(text=...) lookup that matched it before #1046.
    check(has(j, "\"text\":\"SaveDoc\","), "F7: an unreadable live title falls back to the authored name");
    check(!has(j, "OKxBad") && !has(j, "OK\\u0001Bad"), "F7: the junk title bytes never leak into the JSON");
    check(has(j, "\"rect\":{\"left\":320,\"top\":210,\"right\":400,\"bottom\":230},\"enabled\":true,"
                "\"text\":\"SaveDoc\""),
          "F7: the LIVE rect is still used -- only the title was junk, not the record");
    check(has(j, "\"rectSource\":\"ControlRecord\",\"textSource\":\"DITL\",\"liveState\":\"live\""),
          "F7: sources are reported honestly and independently (live rect, authored text)");
    check(has(j, "\"max\":1,\"title\":\"\",\"titleValid\":false}"),
          "F7: live.titleValid discloses that the empty title is a FAILED read, not an untitled control");

    // #1149: type-7 authored bytes identify a control resource and are never emitted as text. Once
    // instantiated, however, the bounded owner-checked ControlRecord title is the live label.
    check(has(j, "\"index\":11,\"type\":\"control\",\"rect\":{\"left\":320,\"top\":240,"
                 "\"right\":400,\"bottom\":260},\"enabled\":true,\"text\":\"On\",\"value\":1"),
          "#1149: resource-control On label and value come from the live ControlRecord");
    check(has(j, "\"index\":12,\"type\":\"control\",\"rect\":{\"left\":320,\"top\":270,"
                 "\"right\":400,\"bottom\":290},\"enabled\":true,\"text\":\"Off\",\"value\":0"),
          "#1149: resource-control Off label and value come from the live ControlRecord");

    // === #1155 F6: a truncated TERecord must say so ------------------------------------------
    check(has(j, "\"source\":\"TERecord\",\"text\":\"zzz"), "F6: W4's oversized edit field is read");
    check(has(j, "\"focused\":true,\"length\":2000,\"complete\":false}"),
          "F6: teLen>1024 reports the FULL guest length plus complete:false, mirroring ParamText -- "
          "without it a 1024-char prefix is indistinguishable from the whole field");

    // === #1155 F4: hidden controls are emitted where pre-#1046 they were dropped ---------------
    //
    // This is not a bug in the serializer -- emitting them is the point, and `hidden:true` states
    // it plainly. It is recorded here as the FIXTURE for the consumer-side regression: a decoy
    // with the same title as a real button now precedes it in the list, so find_item/_find_button
    // matching on text alone pick the wrong one. The Python side is where that gets fixed.
    check(has(j, "\"rect\":{\"left\":16594,\"top\":140,\"right\":16674,\"bottom\":160},\"enabled\":true,"
                "\"value\":0,\"hilite\":0,\"text\":\"Continue\""),
          "F4: the hidden +16384 'Continue' decoy IS emitted from the control list");
    check(has(j, "\"title\":\"Continue\",\"titleValid\":true},\"hidden\":true,\"onScreen\":false,"
                "\"actionable\":false"),
          "F4: the decoy is plainly marked hidden/off-screen/not-actionable");

    // Menu bar: apple role + File menu with Command-key equivalents
    check(has(j, "\"role\":\"apple\""), "apple menu role");
    check(has(j, "\"title\":\"File\""), "File menu title");
    check(has(j, "\"text\":\"New\"") && has(j, "\"cmdKey\":\"N\""), "File ▸ New = ⌘N");
    check(has(j, "\"text\":\"Open\"") && has(j, "\"cmdKey\":\"O\""), "File ▸ Open = ⌘O");
    check(has(j, "\"id\":2,\"menuLeft\":50,\"menuWidth\":120,\"menuHeight\":60"),
          "menu bar exposes MenuBarMenu.menuLeft and MenuInfo dimensions without row geometry");

    // Classic popup inventory: every exposed field is authenticated by mID, selection bounds and
    // selected-label equality. Item order and enable flags come directly from the same MenuInfo.
    check(has(j, "\"type\":\"popupMenu\"") &&
          has(j, "\"popup\":{\"state\":\"available\",\"menuID\":42,\"selectedIndex\":2,"
                 "\"selectedLabel\":\"FileMappingProbe\",\"menuWidth\":180,\"menuHeight\":55"),
          "authenticated popup exposes identity, selection and MenuInfo dimensions");
    check(has(j, "\"index\":1,\"label\":\"Mac OS 9.2.1\",\"enabled\":true") &&
          has(j, "\"index\":2,\"label\":\"FileMappingProbe\",\"enabled\":false") &&
          has(j, "\"index\":3,\"label\":\"Scratch\",\"enabled\":true"),
          "popup inventory preserves ordered labels and exact enable bits");
    check(has(j, "\"text\":\"Decoy\"") &&
          has(j, "\"popup\":{\"state\":\"unavailable\",\"reason\":\"menu-id-mismatch\"}"),
          "mismatched popup fails closed with an explicit reason and no inventory");

    // Direct reader matrix covers every pointer layer plus extent and semantic mismatch guards.
    ControlLive ctl;
    check(read_control_live(0x7700, W3, ctl), "popup control positive-control ControlRecord is live");
    PopupLive pop;
    check(read_popup_live(0x7710, ctl, pop) && pop.available && pop.items.size() == 3,
          "popup direct positive control authenticates");
    uint32 savedDataH = ReadMacInt32(0x7710 + 0x1C);
    w32(0x7710 + 0x1C, 0x100001); read_popup_live(0x7710, ctl, pop);
    check(pop.present && !pop.available && std::string(pop.reason) == "wild-data-handle", "popup rejects wild data handle");
    w32(0x7710 + 0x1C, 0x0FFFFE); read_popup_live(0x7710, ctl, pop);
    check(std::string(pop.reason) == "wild-data-handle",
          "popup rejects even data handle whose 4-byte master crosses guest RAM");
    w32(0x7710 + 0x1C, savedDataH); uint32 savedData = ReadMacInt32(0x7800);
    w32(0x7800, 0); read_popup_live(0x7710, ctl, pop);
    check(std::string(pop.reason) == "nil-private-data", "popup rejects nil private-data master");
    w32(0x7800, 0x100000); read_popup_live(0x7710, ctl, pop);
    check(std::string(pop.reason) == "wild-private-data", "popup rejects private-data extent");
    w32(0x7800, savedData); uint32 savedMenuH = ReadMacInt32(0x7810);
    w32(0x7810, 0); read_popup_live(0x7710, ctl, pop);
    check(std::string(pop.reason) == "nil-menu-handle", "popup rejects nil menu handle");
    w32(0x7810, 0x100001); read_popup_live(0x7710, ctl, pop);
    check(std::string(pop.reason) == "wild-menu-handle", "popup rejects wild menu handle");
    w32(0x7810, 0x0FFFFE); read_popup_live(0x7710, ctl, pop);
    check(std::string(pop.reason) == "wild-menu-handle",
          "popup rejects even menu handle whose 4-byte master crosses guest RAM");
    w32(0x7810, savedMenuH); uint32 savedMI = ReadMacInt32(0x7900);
    w32(0x7900, 0); read_popup_live(0x7710, ctl, pop);
    check(std::string(pop.reason) == "nil-menu-info", "popup rejects nil MenuInfo master");
    w32(0x7900, 0x100000); read_popup_live(0x7710, ctl, pop);
    check(std::string(pop.reason) == "wild-menu-info", "popup rejects MenuInfo header extent");
    w32(0x7900, 0x0FFFF0);                       // fixed header fits; title bytes do not
    w16(0x0FFFF0 + 0x00, 42); w8(0x0FFFF0 + 0x0E, 10);
    read_popup_live(0x7710, ctl, pop);
    check(std::string(pop.reason) == "menu-title-extent", "popup rejects menu-title extent past guest RAM");
    w32(0x7900, savedMI); int16 savedValue = ctl.value;
    w32(0x7900, 0x0FFFE0);                       // header fits; first item extent does not
    w16(0x0FFFE0 + 0x00, 42); w32(0x0FFFE0 + 0x0A, 0xFFFFFFFF);
    w8(0x0FFFE0 + 0x0E, 0); w8(0x0FFFE0 + 0x0F, 32);
    read_popup_live(0x7710, ctl, pop);
    check(std::string(pop.reason) == "menu-item-extent", "popup rejects menu-item extent past guest RAM");
    w32(0x7900, savedMI);
    ctl.value = 0; read_popup_live(0x7710, ctl, pop);
    check(std::string(pop.reason) == "selected-index-out-of-range", "popup rejects zero selection");
    ctl.value = 4; read_popup_live(0x7710, ctl, pop);
    check(std::string(pop.reason) == "selected-index-out-of-range", "popup rejects high selection");
    ctl.value = savedValue; std::string savedTitle = ctl.title;
    const int16 savedMin = ctl.min, savedMax = ctl.max;
    ctl.title = "Wrong"; ctl.max = 9; read_popup_live(0x7710, ctl, pop);
    check(std::string(pop.reason) == "selected-title-mismatch", "popup rejects selected-label mismatch");
    // Mac OS 9.2.2 Finder pop-ups have no title or a caption; a range equal to the items vouches.
    for (const char *title : {"", "Show:"}) {
        ctl.title = title; ctl.min = 1; ctl.max = 3;
        check(read_popup_live(0x7710, ctl, pop) && pop.selectedIndex == 2,
              "popup accepts a caption when the control range is exactly its items");
        ctl.max = 4; read_popup_live(0x7710, ctl, pop);
        check(std::string(pop.reason) == "selected-title-mismatch", "popup rejects a range past its items");
        ctl.min = 0; ctl.max = 3; read_popup_live(0x7710, ctl, pop);
        check(std::string(pop.reason) == "selected-title-mismatch", "popup rejects a zero-based range");
    }
    ctl.min = savedMin; ctl.max = savedMax;
    ctl.title = savedTitle; ctl.titleValid = false; read_popup_live(0x7710, ctl, pop);
    check(std::string(pop.reason) == "selected-title-unavailable", "popup rejects unreadable selected title");
    ctl.titleValid = true;

    // Speculative contrlData -> data -> menuH -> mi derefs hitting unmapped guest VM pages
    // must fail the popup probe closed without aborting the surrounding window snapshot.
    ui_denied = {{savedMI, 2}};
    check(!read_popup_live(0x7710, ctl, pop) && pop.present && !pop.available &&
          std::string(pop.reason) == "unmapped-private-data",
          "popup fails closed to unmapped-private-data on unmapped MenuInfo page");
    std::string jPopUnmapped = serialize_snapshot("popup-unmapped");
    ui_denied.clear();
    check(has(jPopUnmapped, "\"windows\":[") &&
          has(jPopUnmapped, "\"popup\":{\"state\":\"unavailable\",\"reason\":\"unmapped-private-data\"}") &&
          !has(jPopUnmapped, "guest-read-refused"),
          "unmapped speculative CDEF contrlData target does not abort window snapshot");

    ui_denied = {{savedData, 4}};
    std::string jDataUnmapped = serialize_snapshot("popup-data-unmapped");
    ui_denied.clear();
    check(has(jDataUnmapped, "\"windows\":[") &&
          has(jDataUnmapped, "\"popup\":{\"state\":\"unavailable\",\"reason\":\"unmapped-private-data\"}") &&
          !has(jDataUnmapped, "guest-read-refused"),
          "unmapped speculative CDEF private-data target does not abort window snapshot");

    // Unreadable ControlRecord itself (outside speculative popup walk) must still fail closed.
    ui_denied = {{0x7710 + 0x1C, 4}};
    std::string jCtrlUnmapped = serialize_snapshot("ctrl-unmapped");
    ui_denied.clear();
    check(has(jCtrlUnmapped, "\"snapshotStatus\":\"UNAVAILABLE\"") &&
          has(jCtrlUnmapped, "\"snapshotReason\":\"guest-read-refused\""),
          "unmapped ControlRecord contrlData field itself still refuses snapshot");

    // === #1045: modality-semantics controls =====================================================
    //
    // Positive control A: a dBoxProc-variant (1) alert as the FRONT window with an enabled button --
    // the calibrated case where the WDEF-variant inference and the mechanical DialogRecord fact
    // agree (both "modal"/true).
    const uint32 WA = 0xB000;
    w16(WA + 0x6C, 2);                           // dialogKind
    w8 (WA + 0x6E, 1);                           // visible
    w8 (WA + 0x6F, 1);                           // active
    w8 (WA + 0x7E, 1);                           // dBoxProc variant -> "modal"
    w32(WA + 0x72, 0xB210);
    w32(WA + 0x76, 0xB230);
    w32(WA + 0x86, 0xB250);
    w32(WA + 0x98, 0);
    w16(WA + 0xA8, 1);
    w32(WA + 0x9C, 0xB300);
    w32(WA + 0x90, 0);
    wregion(0xB210, 0xB220, 56, 16, 240, 420);
    wregion(0xB230, 0xB240, 60, 20, 236, 416);
    w32(0xB250, 0xB260); wpstr(0xB260, "Alert");
    w32(0xB300, 0xB310); w16(0xB310, 0);
    write_ditl_item(0xB312, 0, 100, 30, 120, 110, 4, false, "OK");

    w32(kWindowList /*0x09D6*/, WA);
    std::string jA = serialize_snapshot("modalityA");
    check(has(jA, "\"frontWindowIsDialogRecord\":true"),
          "dBoxProc alert: front window is mechanically a DialogRecord");
    check(has(jA, "\"wdefVariant\":1"), "dBoxProc alert exposes the raw WDEF variant byte");
    check(has(jA, "\"modality\":\"modal\""), "dBoxProc alert's variant maps to the modal label");
    check(has(jA, "\"modalActive\":true"),
          "dBoxProc alert: the variant inference and the DialogRecord fact agree here");

    // Positive control B / negative control: a MODELESS-variant (2, not 1/3/5) alert as the front
    // window -- mirrors the captured Setup Assistant quit-alert fixture (#1028): windowKind==2 is
    // true (the SAME mechanical fact [APP]'s modal=1 reported for that alert) but the WDEF variant
    // does not decode to "modal"/"movableModal". This is the exact case the old bare `modalActive`
    // boolean got wrong for #1027/#1028 -- a DialogRecord alone must NOT by itself assert runtime
    // modality, and the two source-labeled fields below now let a consumer see WHY they disagree.
    const uint32 WC = 0xC000;
    w16(WC + 0x6C, 2);                           // dialogKind
    w8 (WC + 0x6E, 1);                           // visible
    w8 (WC + 0x6F, 1);                           // active
    w8 (WC + 0x7E, 2);                           // variant 2 (not 1/3/5) -> "modeless"
    w32(WC + 0x72, 0xC210);
    w32(WC + 0x76, 0xC230);
    w32(WC + 0x86, 0xC250);
    w32(WC + 0x98, 0);
    w16(WC + 0xA8, 1);
    w32(WC + 0x9C, 0xC300);
    w32(WC + 0x90, 0);
    wregion(0xC210, 0xC220, 56, 16, 240, 420);
    wregion(0xC230, 0xC240, 60, 20, 236, 416);
    w32(0xC250, 0xC260); wpstr(0xC260, "");
    w32(0xC300, 0xC310); w16(0xC310, 0);
    write_ditl_item(0xC312, 0, 100, 30, 120, 110, 4, false, "OK");

    w32(kWindowList, WC);
    std::string jC = serialize_snapshot("modalityC");
    check(has(jC, "\"frontWindowIsDialogRecord\":true"),
          "modeless alert: front window is STILL mechanically a DialogRecord");
    check(has(jC, "\"wdefVariant\":2"), "modeless alert exposes the raw WDEF variant byte");
    check(has(jC, "\"modality\":\"modeless\""), "non-1/3/5 variant is labeled modeless, not modal");
    check(has(jC, "\"modalActive\":false"),
          "negative control: a bare DialogRecord (frontWindowIsDialogRecord:true) does not by "
          "itself make modalActive true -- the two fields are free to disagree");
    check(has(jC, "\"modalitySource\":\"wdefVariant\""),
          "modality is labeled with its source, not presented as measured fact");

    // A request samples the current two bytes, including ROM's ffff initialization value.
    // Default product JSON stays unchanged; the native wire or an explicit
    // passive diagnostic samples this chain, including wire-OFF measured zero.
    check(!has(j, "\"nvramService\""), "default snapshot omits native-wire service witness");
    setenv("NS_NVRAM_NATIVE_WIRE", "1", 1);
    w32(0x02b6, 0x19000); w32(0x192fc, 0x12345678);
    std::string nv = serialize_snapshot("native-service");
    check(has(nv, "\"nvramService\":") && has(nv, "\"expandMemHex\":\"00019000\",\"address\":\"0x000192fc\",\"valueHex\":\"12345678\""),
          "service witness follows ExpandMem at $02b6 then $02fc with typed big-endian READ4");
    w32(0x192fc, 0);
    check(has(serialize_snapshot("zero-service"), "\"valueHex\":\"00000000\""),
          "readable null service is measured zero, distinct from unavailable");
    for (uint32 invalid : {0u, 0xffffff00u, RAMSize - 0x02fe}) {
        w32(0x02b6, invalid); nv = serialize_snapshot("bad-expandmem");
        check(has(nv, "\"nvramService\":") && has(nv, "\"view\":\"guest-logical-memory\",\"status\":\"unavailable\",\"valueHex\":null") && has(nv, "\"windows\""),
              "null/overflow/truncated ExpandMem chain fails only its sample closed");
    }
    w32(0x02b6, 0x19000);
    for (uint32 denied : {0x02b6u, 0x192fcu}) {
        ui_denied.push_back({denied,4}); nv = serialize_snapshot("denied-service"); ui_denied.clear();
        check(has(nv, "\"view\":\"guest-logical-memory\",\"status\":\"unavailable\",\"valueHex\":null") && has(nv, "\"windows\""),
              "provider-denied pointer or service retains UI and never invents a pointer");
    }
    unsetenv("NS_NVRAM_NATIVE_WIRE");
    setenv("NS_NVRAM_SERVICE_WITNESS", "0", 1);
    check(!has(serialize_snapshot("witness-disabled"), "\"nvramService\""),
          "passive witness requires literal1 and does not infer service from omission");
    setenv("NS_NVRAM_SERVICE_WITNESS", "1", 1);
    w32(0x02b6, 0x19000); w32(0x192fc, 0);
    check(has(serialize_snapshot("wire-off-zero"), "\"valueHex\":\"00000000\""),
          "explicit passive witness measures null service with wire-OFF");
    w32(0x192fc, 0x12345678);
    check(has(serialize_snapshot("wire-off-nonzero"), "\"valueHex\":\"12345678\""),
          "wire-OFF witness reads actual guest value rather than hardcoding null");
    w32(0x02b6, 0);
    check(has(serialize_snapshot("wire-off-unavailable"), "\"status\":\"unavailable\",\"valueHex\":null"),
          "wire-OFF unreadable chain remains unavailable instead of measured zero");
    unsetenv("NS_NVRAM_SERVICE_WITNESS");

    // A sample is not a transition trace or evidence about who wrote the cell.
    w16(0x0AF0, 0xffff);
    char rpc[16384];
    ns_ui_snapshot_json(rpc, sizeof(rpc));
    check(has(rpc, "\"status\":\"readable\",\"valueHex\":\"ffff\""),
          "RPC snapshot reads current DSErrCode initialization value");
    w16(0x0AF0, 0x0002);
    std::string jD = serialize_snapshot("dserr2");
    check(has(jD, "\"status\":\"readable\",\"valueHex\":\"0002\""),
          "file snapshot reads current DSErrCode error value");
    RAMBase = 0x1000; // the low-memory cell is now outside the declared mapped guest RAM view
    std::string jUnavailable = serialize_snapshot("dserr-unavailable");
    check(has(jUnavailable, "\"status\":\"unavailable\",\"valueHex\":null"),
          "unmapped DSErrCode is explicitly unavailable, not silently zero");
    check(has(jUnavailable, "\"view\":\"guest-low-memory\",\"status\":\"unavailable\",\"valueHex\":null},\"screen\""),
          "unmapped HiliteRGB is explicitly unavailable, not reported as black");
    RAMBase = 0;

    // Exercise the actual file transport: census is request+env+idle-provider
    // opt-in, while ordinary snapshots and RPC remain query-free.
    char dir_template[] = "/tmp/ns-process-census-XXXXXX";
    char *dir = mkdtemp(dir_template);
    check(dir != nullptr, "create transport fixture directory");
    if (dir) {
        census_dir = dir;
        setenv("NS_UI_DUMP_DIR", dir, 1);
        unsetenv("NS_UI_PROCESS_CENSUS");
        const std::string request = "{\"nonce\":\"bound-token\",\"processes\":\"census-v1\"}";
        write_atomic(census_dir, "ns_ui.req", request);
        ui_introspect_service(fake_census);
        check(census_calls == 0 && has(read_file(census_dir + "/ns_ui.A.json"), "disabled"),
              "unarmed census refuses without calling guest provider");
        setenv("NS_UI_PROCESS_CENSUS", "1", 1);
        write_atomic(census_dir, "ns_ui.req", "{\"nonce\":\"ordinary\"}");
        ui_introspect_service(fake_census);
        check(census_calls == 0 && !has(read_file(census_dir + "/ns_ui.A.json"), "processCensus"),
              "ordinary request remains query-free even when environment is armed");
        ns_ui_snapshot_json(rpc, sizeof(rpc));
        check(census_calls == 0 && !has(rpc, "processCensus"), "RPC remains query-free");
        write_atomic(census_dir, "ns_ui.req", request);
        ui_introspect_service();
        check(census_calls == 0 && has(read_file(census_dir + "/ns_ui.A.json"), "no-idle-provider"),
              "request without idle provider refuses");
        write_atomic(census_dir, "ns_ui.req", request);
        ui_introspect_service(fake_census);
        check(census_calls == 1 && has(read_file(census_dir + "/ns_ui.A.json"), "\"processCensus\":{\"nonce\":\"bound-token\""),
              "census payload binds the outer request nonce");
        check(has(read_file(census_dir + "/ns_ui.done"), "bound-token") &&
              has(read_file(census_dir + "/ns_ui.req"), "nested"),
              "nested service cannot consume a request or replace outer sentinel");
        unlink((census_dir + "/ns_ui.done").c_str());
        for (const std::string &bad : {
                std::string("{\"processes\":\"census-v1\"}"),
                std::string("{\"nonce\":null,\"processes\":\"census-v1\"}"),
                std::string("{\"nonce\":42,\"processes\":\"census-v1\"}"),
                std::string("{\"nonce\":\"one\",\"nonce\":\"two\",\"processes\":\"census-v1\"}"),
                std::string("{\"nested\":{\"nonce\":\"one\",\"processes\":\"census-v1\"}}"),
                std::string("{\"nonce\":\"one\\\\two\",\"processes\":\"census-v1\"}"),
                std::string("{\"nonce\":\"one\",\"processes\":\"census-v1\",}"),
                std::string("{\"nonce\":\"one\",\"processes\":\"census-v1\"} trailing"),
                std::string("{\"nonce\":\"") + std::string(65, 'a') + "\",\"processes\":\"census-v1\"}"}) {
            write_atomic(census_dir, "ns_ui.req", bad);
            ui_introspect_service(fake_census);
            check(census_calls == 1 && access((census_dir + "/ns_ui.done").c_str(), F_OK) != 0,
                  "malformed census request cannot publish a sentinel or execute guest code");
        }
        std::string parsed;
        check(census_request_nonce(" { \"processes\" : \"census-v1\", \"screenshot\": false,"
              "\"backends\":[\"A\"], \"nonce\":\"valid_token-1\" } ", parsed) && parsed == "valid_token-1",
              "valid reordered census request with normal optional fields is accepted");
        unsetenv("NS_UI_FOREGROUND_SNAPSHOT");
        const std::string owner_request = "{\"nonce\":\"owner-1\",\"ownership\":\"foreground-v1\"}";
        write_atomic(census_dir, "ns_ui.req", owner_request);
        ui_introspect_service(nullptr, fake_foreground);
        check(foreground_calls == 0 && has(read_file(census_dir + "/ns_ui.A.json"), "disabled"),
              "foreground request requires independent launch gate");
        setenv("NS_UI_FOREGROUND_SNAPSHOT", "1", 1);
        write_atomic(census_dir, "ns_ui.req", "{\"nonce\":\"ordinary-again\"}");
        ui_introspect_service(nullptr, fake_foreground);
        ns_ui_snapshot_json(rpc, sizeof(rpc));
        check(foreground_calls == 0 && !has(rpc, "uiOwnership"), "ordinary and RPC remain query-free");
        foreground_background = true;
        write_atomic(census_dir, "ns_ui.req", owner_request);
        ui_introspect_service(nullptr, fake_foreground);
        check(read_file(census_dir + "/ns_ui.req") == owner_request,
              "background callback restores exact pending request without replacing its nonce");
        foreground_background = false;
        ui_introspect_service(nullptr, fake_foreground);
        check(foreground_calls == 2 && has(read_file(census_dir + "/ns_ui.A.json"), "\"status\":\"QUALIFIED\""),
              "same request fulfills on foreground context after background deferral");
        foreground_background = true; foreground_replace = true;
        write_atomic(census_dir, "ns_ui.req", "{\"nonce\":\"abandoned\",\"ownership\":\"foreground-v1\"}");
        ui_introspect_service(nullptr, fake_foreground);
        check(has(read_file(census_dir + "/ns_ui.req"), "replacement"),
              "deferred request cannot overwrite host replacement");
        foreground_background = false; foreground_replace = false;
        ui_introspect_service(nullptr, fake_foreground);
        check(has(read_file(census_dir + "/ns_ui.done"), "replacement") &&
              !has(read_file(census_dir + "/ns_ui.done"), "abandoned"),
              "completion is bound to replacement nonce");
        foreground_background = true;
        write_atomic(census_dir, "ns_ui.req", "{\"nonce\":\"expires\",\"ownership\":\"foreground-v1\"}");
        ui_introspect_service(nullptr, fake_foreground);
        usleep(2600000);
        const unsigned calls_before_expiry = foreground_calls;
        ui_introspect_service(nullptr, fake_foreground);
        check(foreground_calls == calls_before_expiry &&
              has(read_file(census_dir + "/ns_ui.A.json"), "foreground-budget"),
              "permanent mismatch expires without resetting deadline or issuing another query");
        foreground_background = false;
        foreground_late = true;
        write_atomic(census_dir, "ns_ui.req", "{\"nonce\":\"late-owner\",\"ownership\":\"foreground-v1\"}");
        ui_introspect_service(nullptr, fake_foreground);
        check(has(read_file(census_dir + "/ns_ui.A.json"), "foreground-budget") &&
              !has(read_file(census_dir + "/ns_ui.A.json"), "\"status\":\"QUALIFIED\""),
              "late qualified callback cannot publish foreground success");
        foreground_late = false;
        const auto phase_request = [](const char *nonce) {
            return std::string("{\"nonce\":\"") + nonce +
                   "\",\"ownership\":\"foreground-v1\",\"contractPhase\":\"wp3-stage1-v1\"}";
        };
        const auto reply = [&]() { return read_file(census_dir + "/ns_ui.A.json"); };
        const auto done = [&]() { return read_file(census_dir + "/ns_ui.done"); };
        const auto serve = [&](const char *nonce) {
            write_atomic(census_dir, "ns_ui.req", phase_request(nonce));
            ui_introspect_service(nullptr, fake_foreground);
        };
        const auto guest_before = ram;
        serve("phase-disabled");
        check(has(reply(), "\"contractPhase\":{\"version\":1,\"status\":\"unavailable\",\"reason\":\"disabled\"}") &&
              has(done(), "phase-disabled"), "explicit phase request reports disabled without numbers");
        setenv("NS_CONTRACT_TRIPWIRE", "1", 1);
        ns_contract_tripwire_init();
        unsetenv("NS_CONTRACT_TRIPWIRE");
        ns_wp3_phase::bind_cpu_owner();
        const unsigned wrong_owner_calls = foreground_calls;
        const unsigned wrong_owner_reads = ui_read_checks;
        std::thread other([&]() { serve("other-thread"); });
        other.join();
        check(has(reply(), "\"reason\":\"wrong-owner\"") && has(done(), "other-thread") &&
              foreground_calls == wrong_owner_calls && ui_read_checks == wrong_owner_reads,
              "non-owner cannot produce a phase sample or invoke the guest provider");

        foreground_work_after = true;
        serve("phase-own");
        foreground_work_after = false;
        check(has(reply(), "\"nonce\":\"phase-own\"") && has(done(), "phase-own") &&
              has(reply(), "\"contractPhase\":{\"version\":1,\"status\":\"captured\"") &&
              has(reply(), "\"dec\":{\"hits\":0,\"equal\":0,\"differ\":0,\"live\":null,\"forge\":null") &&
              ns_ct_state().c[NS_CT_FORGE_COPY_IPL_DEC].hits == 1,
              "paired snapshot and sentinel use the outer nonce and precede trailing guest work");
        const auto prior_reply = reply();
        const auto prior_done = done();
        write_atomic(census_dir, "ns_ui.req",
                     "{\"nonce\":\"one\",\"nonce\":\"two\",\"ownership\":\"foreground-v1\","
                     "\"contractPhase\":\"wp3-stage1-v1\"}");
        ui_introspect_service(nullptr, fake_foreground);
        check(reply() == prior_reply && done() == prior_done,
              "duplicate nonce leaves only the stale prior reply and sentinel");
        write_atomic(census_dir, "ns_ui.req",
                     "{\"nonce\":\"two\",\"ownership\":\"foreground-v1\","
                     "\"contractPhase\":\"wp3-stage1-v1\",\"contractPhase\":\"wp3-stage1-v1\"}");
        ui_introspect_service(nullptr, fake_foreground);
        check(reply() == prior_reply && done() == prior_done,
              "duplicate phase field cannot provide a new nonce-bound reply");

        foreground_replace = true;
        serve("phase-abandoned");
        foreground_replace = false;
        check(reply() == prior_reply && done() == prior_done &&
              has(read_file(census_dir + "/ns_ui.req"), "replacement"),
              "nested foreground service cannot publish an abandoned sample or consume its replacement");
        ui_introspect_service(nullptr, fake_foreground);
        ns_ui_snapshot_json(rpc, sizeof(rpc));
        check(has(done(), "replacement") && !has(reply(), "\"contractPhase\"") &&
              !has(rpc, "\"contractPhase\""), "ordinary foreground and RPC omit the phase field");

        write_atomic(census_dir, "ns_ui.req", phase_request("unqualified"));
        ui_introspect_service();
        check(has(done(), "unqualified") &&
              has(reply(), "\"contractPhase\":{\"version\":1,\"status\":\"unavailable\","
                           "\"reason\":\"foreground-unqualified\"}"),
              "missing qualification cannot publish a captured phase");
        const std::string payload_path = census_dir + "/ns_ui.A.json";
        unlink(payload_path.c_str());
        check(mkdir(payload_path.c_str(), 0700) == 0, "block atomic payload publication");
        serve("phase-output-failure");
        check(has(done(), "unqualified") && !has(done(), "phase-output-failure"),
              "failed phase payload publication never advances the sentinel");
        rmdir(payload_path.c_str());
        check(ram == guest_before, "phase observation and refusal paths leave synthetic guest RAM intact");
        unsetenv("NS_UI_FOREGROUND_SNAPSHOT");
        for (const char *f : {"ns_ui.req", ".ns_ui.req.consumed", "ns_ui.A.json", "ns_ui.done"})
            unlink((census_dir + "/" + f).c_str());
        rmdir(dir);
        unsetenv("NS_UI_DUMP_DIR"); unsetenv("NS_UI_PROCESS_CENSUS");
    }

    // A refused copied span cannot masquerade as an empty healthy desktop.
    ui_denied = {{0x16a,4}};
    std::string refused = serialize_snapshot("refused-copy");
    check(has(refused,"\"snapshotStatus\":\"UNAVAILABLE\"") &&
          has(refused,"refused-copy") && !has(refused,"\"windows\""),
          "typed read refusal publishes no synthetic window verdict");
    ui_denied.clear();
    check(!has(serialize_snapshot("restored-copy"),"guest-read-refused"),
          "copied snapshot scope recovers after refusal");
    check(ui_read_checks > 0 && ui_read_copies.empty() && ui_read_total == 0,
          "live READ positive control and bounded host copies released at snapshot exit");

    // === #3537 PR 1c: MenuList lastRight, menuTitleRight, submenus, 4B item trailers, bounds guards ===
    {
        const uint32 savedMenuList = ReadMacInt32(0x0A1C);
        auto write_menu_item = [](uint32 p, const char *text, uint8 iconOrScript,
                                  uint8 cmdChar, uint8 markChar, uint8 style) -> uint32 {
            wpstr(p, text);
            uint8 len = (uint8)strlen(text);
            w8(p + 1 + len + 0, iconOrScript);
            w8(p + 1 + len + 1, cmdChar);
            w8(p + 1 + len + 2, markChar);
            w8(p + 1 + len + 3, style);
            return p + 1 + len + 4;
        };

        w32(0x0A1C, 0x60000);
        w32(0x60000, 0x60100);
        // 32-bit Memory Manager block header preceding MenuList master pointer (flags_word @ -12, size_word @ -8):
        // logical size = 6 (MenuBarHeader) + 12 (2 bar menus) + 6 (HMenuBarHeader) + 6 (1 submenu) = 30.
        w32(0x60100 - 12, 0x80000000u);
        w32(0x60100 - 8, 12u + 30u);
        w16(0x60100, 12);          // lastMenu = 2 * 6
        w16(0x60102, 148);         // lastRight
        w16(0x60104, 128);         // mbResID
        w32(0x60106, 0x61000);     // bar[0] MenuHandle
        w16(0x6010A, 10);          // bar[0] menuLeft
        w32(0x6010C, 0x61200);     // bar[1] MenuHandle
        w16(0x60110, 64);          // bar[1] menuLeft

        // bar[0]: Apple menu
        w32(0x61000, 0x61100);
        w16(0x61100 + 0x00, 1);
        w16(0x61100 + 0x02, 90); w16(0x61100 + 0x04, 40);
        w32(0x61100 + 0x0A, 0xFFFFFFFF);
        w8(0x61100 + 0x0E, 1); w8(0x61100 + 0x0F, 0x14);
        uint32 p = write_menu_item(0x61110, "About", 5, 0x00, 0x2A, 1);
        w8(p, 0);

        // bar[1]: File menu with normal cmdKey item and submenu item (cmdChar == 0x1B)
        w32(0x61200, 0x61300);
        w16(0x61300 + 0x00, 2);
        w16(0x61300 + 0x02, 120); w16(0x61300 + 0x04, 60);
        w32(0x61300 + 0x0A, 0xFFFFFFFF);
        wpstr(0x61300 + 0x0E, "File");
        p = 0x61300 + 0x0F + 4;
        p = write_menu_item(p, "New", 1, 'N', 0x00, 2);
        p = write_menu_item(p, "Export", 2, 0x1B, 153, 4);
        p = write_menu_item(p, "ScriptItem", 7, 0x1C, 99, 1);
        w8(p, 0);

        // HMenuBarHeader @ 0x60100 + 6 + 12 = 0x60112
        w16(0x60112, 6);           // lastHMenu = 1 * 6
        w32(0x60114, 0);           // menuTitleBits
        w32(0x60118, 0x62000);     // submenu[0] MenuHandle
        w16(0x6011C, 0);
        w32(0x62000, 0x62100);
        w16(0x62100 + 0x00, 153);
        w16(0x62100 + 0x02, 140); w16(0x62100 + 0x04, 45);
        w32(0x62100 + 0x0A, 0xFFFFFFFF);
        wpstr(0x62100 + 0x0E, "Format");
        p = 0x62100 + 0x0F + 6;
        p = write_menu_item(p, "PDF", 3, 'P', 0x12, 8);
        w8(p, 0);

        std::string mj = serialize_snapshot("menulist-full");
        check(has(mj, "\"height\":20,\"lastRight\":148,\"menus\":["),
              "MenuList exposes MenuBarHeader.lastRight");
        check(has(mj, "\"id\":1,\"menuLeft\":10,\"menuWidth\":90,\"menuHeight\":40,\"menuTitleRight\":64"),
              "menu[0].menuTitleRight equals menu[1].menuLeft");
        check(has(mj, "\"id\":2,\"menuLeft\":64,\"menuWidth\":120,\"menuHeight\":60,\"menuTitleRight\":148"),
              "last bar menu menuTitleRight equals lastRight");
        check(has(mj, "\"text\":\"About\",\"iconOrScript\":5,\"markChar\":42,\"style\":1"),
              "4B item trailer emits iconOrScript, non-submenu markChar, style");
        check(has(mj, "\"text\":\"New\",\"cmdKey\":\"N\",\"iconOrScript\":1,\"markChar\":0,\"style\":2"),
              "cmdKey item emits iconOrScript, markChar, style alongside cmdKey");
        check(has(mj, "\"text\":\"Export\",\"submenu\":153,\"iconOrScript\":2,\"style\":4}"),
              "submenu item (0x1B) omits markChar and emits submenu, iconOrScript, style");
        check(has(mj, "\"text\":\"ScriptItem\",\"iconOrScript\":7,\"style\":1}"),
              "cmdChar 0x1C..0x1E omits cmdKey and suppresses non-check markChar");
        check(has(mj, "\"submenus\":[{\"id\":153,\"menuWidth\":140,\"menuHeight\":45,\"enabled\":true,"
                      "\"title\":\"Format\",\"items\":[{\"index\":1,\"enabled\":true,\"text\":\"PDF\","
                      "\"cmdKey\":\"P\",\"iconOrScript\":3,\"markChar\":18,\"style\":8}]}]"),
              "hierarchical submenu past lastMenu is emitted in separate submenus array");
        const size_t menus_pos = mj.find("\"menus\":[");
        const size_t submenus_pos = mj.find("\"submenus\":[");
        const size_t format_pos = mj.find("\"id\":153");
        check(menus_pos != std::string::npos && submenus_pos != std::string::npos &&
              format_pos > submenus_pos,
              "submenus are never mixed into menuBar.menus");

        // Bounds/corruption guards for submenus and bar handles
        const uint32 savedSubH = ReadMacInt32(0x60118);
        w32(0x60118, 0x0FFFFF);
        std::string bad_sub_h = serialize_snapshot("sub-bad-handle");
        check(has(bad_sub_h, "\"submenus\":[]"), "corrupt submenu handle fails closed to empty submenus");
        w32(0x60118, savedSubH);

        // Non-terminated submenu MenuInfo (missing 0-length terminator)
        const uint32 savedTermAddr = p;
        for (int k = 0; k < 260; k++) {
            w8(0x62115 + (uint32)k * 6u, 1);
            w8(0x62115 + (uint32)k * 6u + 1u, 'X');
            w32(0x62115 + (uint32)k * 6u + 2u, 0);
        }
        std::string unterminated_sub = serialize_snapshot("sub-unterminated");
        check(has(unterminated_sub, "\"submenus\":[]"),
              "unterminated submenu MenuInfo is rejected by item-limit bounds guard");
        w8(savedTermAddr, 0);

        // Wild HMenuBarHeader.lastHMenu
        w16(0x60112, 5);
        check(has(serialize_snapshot("sub-bad-lasthmenu"), "\"submenus\":[]"),
              "non-multiple-of-6 lastHMenu is rejected");
        w16(0x60112, 6);

        // Nil bar MenuHandle slot is skipped defensively without dropping subsequent menus
        const uint32 savedBar0 = ReadMacInt32(0x60106);
        w32(0x60106, 0);
        std::string nil_bar_h = serialize_snapshot("bar-nil-slot");
        check(!has(nil_bar_h, "\"id\":1,") && has(nil_bar_h, "\"id\":2,"),
              "nil bar MenuHandle slot is skipped and later menus still emit");
        w32(0x60106, savedBar0);

        // Bar MenuHandle crossing guest RAM end stops bar walk safely
        w32(0x6010C, 0x0FFFFE);
        std::string bad_bar_h = serialize_snapshot("bar-bad-handle");
        check(has(bad_bar_h, "\"id\":1,") && !has(bad_bar_h, "\"id\":2,"),
              "wild bar MenuHandle stops walk without crashing");

        w32(0x0A1C, savedMenuList);
    }

    // === #3537 PR 1c: CPU-thread atomic UI snapshot mailbox tests ===
    {
        // 1. Fail-fast when no wake hook is active
        ns_ui_snapshot_set_wake_hook(nullptr);
        std::string no_cpu = ns_ui_snapshot_rpc("caller-no-cpu", 1000);
        check(has(no_cpu, "\"nonce\":\"caller-no-cpu\"") &&
              has(no_cpu, "\"snapshotReason\":\"cpu-not-running\""),
              "ns_ui_snapshot_rpc fails fast with cpu-not-running when CPU is inactive");

        // 2. Wake hook + mock CPU thread: caller nonce echo + 0-arg sequence nonce generation
        static std::atomic<bool> mock_cpu_stop{false};
        static std::atomic<bool> mock_cpu_busy_wake{true};
        mock_cpu_stop.store(false, std::memory_order_release);
        mock_cpu_busy_wake.store(true, std::memory_order_release);
        ns_ui_snapshot_set_wake_hook([]() -> bool {
            return mock_cpu_busy_wake.load(std::memory_order_acquire);
        });
        std::thread mock_cpu([&]() {
            while (!mock_cpu_stop.load(std::memory_order_acquire)) {
                if (ns_ui_snapshot_mailbox_pending()) {
                    ns_ui_snapshot_mailbox_service();
                }
                usleep(200);
            }
        });

        std::string echoed = ns_ui_snapshot_rpc("explicit-nonce-77", 1000);
        check(has(echoed, "\"nonce\":\"explicit-nonce-77\"") &&
              has(echoed, "\"menuBar\":{") && has(echoed, "\"windows\":["),
              "mailbox echoes caller-supplied nonce on live round-trip");

        std::string z1 = ns_ui_snapshot_rpc("", 1000);
        std::string z2 = ns_ui_snapshot_rpc("", 1000);
        auto extract_nonce = [](const std::string &s) -> std::string {
            return json_str_field(s, "nonce");
        };
        std::string zn1 = extract_nonce(z1);
        std::string zn2 = extract_nonce(z2);
        check(!zn1.empty() && !zn2.empty() && zn1 != zn2 &&
              zn1.rfind("rpc-", 0) == 0 && zn2.rfind("rpc-", 0) == 0,
              "0-arg callers receive distinct per-request sequence nonces");

        // 3. Unbounded >16 KiB reply (proving removal of static char buf[16384] cap)
        const uint32 savedMenuList = ReadMacInt32(0x0A1C);
        w32(0x0A1C, 0x70000);
        w32(0x70000, 0x70100);
        w16(0x70100, 6);
        w16(0x70102, 80);
        w32(0x70106, 0x71000);
        w16(0x7010A, 10);
        w32(0x71000, 0x71100);
        w16(0x71100 + 0x00, 99);
        w16(0x71100 + 0x02, 200); w16(0x71100 + 0x04, 800);
        w32(0x71100 + 0x0A, 0xFFFFFFFF);
        wpstr(0x71100 + 0x0E, "BigMenu");
        uint32 bp = 0x71100 + 0x0F + 7;
        for (int bi = 0; bi < 220; bi++) {
            char label[48];
            snprintf(label, sizeof(label), "BigMenuItem-%03d-ABCDEFGHIJKLMNOPQRSTUVWXYZ", bi);
            wpstr(bp, label);
            uint8 len = (uint8)strlen(label);
            w32(bp + 1 + len, 0);
            bp += 1 + len + 4;
        }
        w8(bp, 0);
        std::string big_reply = ns_ui_snapshot_rpc("big-payload", 2000);
        w32(0x0A1C, savedMenuList);
        check(big_reply.size() > 16384 && big_reply.front() == '{' && big_reply.back() == '}' &&
              has(big_reply, "\"frontWindowIndex\":"),
              "mailbox returns unbounded >16 KiB JSON snapshot intact");

        // 4. Concurrent RPC caller stress test against mock CPU thread
        std::atomic<int> stress_bad{0};
        std::atomic<int> stress_ok{0};
        auto stress_fn = [&](int tid) {
            for (int it = 0; it < 40; it++) {
                std::string n = "stress-" + std::to_string(tid) + "-" + std::to_string(it);
                std::string r = ns_ui_snapshot_rpc(n, 1000);
                if (!has(r, ("\"nonce\":\"" + n + "\"").c_str())) {
                    stress_bad.fetch_add(1, std::memory_order_relaxed);
                } else if (has(r, "\"menuBar\":{")) {
                    stress_ok.fetch_add(1, std::memory_order_relaxed);
                } else if (!has(r, "\"snapshotReason\":\"snapshot-busy\"")) {
                    stress_bad.fetch_add(1, std::memory_order_relaxed);
                }
            }
        };
        std::thread st1(stress_fn, 1), st2(stress_fn, 2);
        st1.join(); st2.join();
        check(stress_bad.load() == 0 && stress_ok.load() > 0,
              "concurrent RPC callers never observe corrupt replies or UAF");

        mock_cpu_stop.store(true, std::memory_order_release);
        mock_cpu.join();

        // 5. Timeout + Abandoned cleanup state machine (zero leak / zero UAF)
        std::string timeout_reply = ns_ui_snapshot_rpc("will-timeout", 5);
        check(has(timeout_reply, "\"nonce\":\"will-timeout\"") &&
              has(timeout_reply, "\"snapshotReason\":\"snapshot-timeout\"") &&
              ns_ui_snapshot_mailbox_for_test().state() == ns_ui_snapshot::Mailbox::State::Idle,
              "timeout cancels pending request cleanly back to Idle");

        auto &mb = ns_ui_snapshot_mailbox_for_test();
        std::string eff;
        check(mb.request("abandon-check", &eff) && eff == "abandon-check",
              "mailbox reserves for abandonment test");
        check(mb.claim(), "writer claims Pending -> Writing");
        mb.writer_reply().assign(32768, 'z');
        check(mb.cancel(), "cancel while Writing transitions to Abandoned (returns true)");
        check(mb.state() == ns_ui_snapshot::Mailbox::State::Abandoned,
              "mailbox stays Abandoned until active writer completes");
        check(!mb.request("blocked-while-abandoned"),
              "new requests are rejected while writer still holds Abandoned slot");
        check(!mb.complete(), "writer complete() sees Abandoned, frees buffer, returns false");
        check(mb.state() == ns_ui_snapshot::Mailbox::State::Idle,
              "writer complete() reopens Abandoned slot to Idle");

        ns_ui_snapshot_set_wake_hook(nullptr);
    }

    // === #3575 PR 1b: 9 speculative-deref containment sites, MenuList MM bounds, kDlgDefItem, RPC parity ===
    {
        // Restore W1 as WindowList head (W1 -> W2 -> W3 -> W4) for full containment coverage.
        const uint32 savedWL = ReadMacInt32(kWindowList);
        w32(kWindowList, 0x2000);

        // Site 1: read_screen_depth() denied on MainDevice/GDevice/PixMap -> depth=0, no abort.
        w32(0x08A4, 0x5500);
        w32(0x5500, 0x5510);
        w32(0x5510 + 0x16, 0x5520);
        w32(0x5520, 0x5530);
        w16(0x5530 + 0x20, 8);
        check(has(serialize_snapshot("depth-ok"), "\"depth\":8}"), "screen depth reads 8 when mapped");
        ui_denied = {{0x5530, 0x22}};
        std::string s1 = serialize_snapshot("site1-depth");
        ui_denied.clear();
        check(!has(s1, "guest-read-refused") && has(s1, "\"depth\":0}") && has(s1, "\"windows\":["),
              "site 1: denied PixMap in read_screen_depth() yields depth=0 without aborting snapshot");
        w32(0x08A4, 0);

        // Site 2: region_bbox() denied -> suspect=true on W1, no abort.
        ui_denied = {{0x2210, 10}};
        std::string s2 = serialize_snapshot("site2-rgn");
        ui_denied.clear();
        check(!has(s2, "guest-read-refused") && has(s2, "\"title\":\"Installer\"") && has(s2, "\"suspect\":true"),
              "site 2: denied region_bbox() marks window suspect without aborting snapshot");

        // Site 3: window_title() denied -> suspect=true on W1, no abort.
        ui_denied = {{0x2410, 4}};
        std::string s3 = serialize_snapshot("site3-title");
        ui_denied.clear();
        check(!has(s3, "guest-read-refused") && has(s3, "\"suspect\":true") && has(s3, "\"title\":\"Save\""),
              "site 3: denied window_title() marks window suspect without aborting snapshot");

        // Site 4: read_control_live() record denied -> wild-handle/suspect; title denied -> titleValid:false + authored fallback.
        ui_denied = {{0x7010 + kCtrlOwner, 4}};
        std::string s4a = serialize_snapshot("site4-ctrl-rec");
        ui_denied.clear();
        check(!has(s4a, "guest-read-refused") && has(s4a, "\"liveState\":\"suspect\",\"liveReason\":\"wild-handle\""),
              "site 4a: denied ControlRecord fails closed to wild-handle without aborting snapshot");

        ui_denied = {{0x7010 + kCtrlTitle + 1, 2}};
        std::string s4b = serialize_snapshot("site4-ctrl-title");
        ui_denied.clear();
        check(!has(s4b, "guest-read-refused") && has(s4b, "\"text\":\"OK\"") && has(s4b, "\"titleValid\":false"),
              "site 4b: denied ControlRecord title falls back to authored text with titleValid:false");

        // Site 5: serialize_window_controls() denied on W1 controlList ControlRecord -> stops walk cleanly, no abort.
        ui_denied = {{0x2E10, 0x2B}};
        std::string s5 = serialize_snapshot("site5-win-ctrls");
        ui_denied.clear();
        check(!has(s5, "guest-read-refused") && has(s5, "\"title\":\"Installer\",\"windowClass\":\"document\"") &&
              has(s5, "\"title\":\"Save\"") && has(s5, "\"items\":[],\"itemsIncomplete\":true"),
              "site 5: denied controlList ControlRecord stops control walk cleanly and says so");

        // #343: a control chain past the item limit is cut off and says so; a complete one does not.
        check(!has(serialize_snapshot("complete-ctrls"), "itemsIncomplete"),
              "complete item lists carry no itemsIncomplete");
        w32(0x2E10, 0x2E00);                         // nextControl -> itself
        std::string cut = serialize_snapshot("cut-ctrls");
        w32(0x2E10, 0x2F00);
        check(has(cut, "{\"index\":255,") && !has(cut, "{\"index\":256,") && has(cut, "],\"itemsIncomplete\":true}"),
              "a control chain past the limit stops at 255 items and is marked incomplete");

        // Site 6: read_dastring() / ParamText denied -> paramtext-unreadable, no abort.
        ui_denied = {{0x9010, 4}};
        std::string s6 = serialize_snapshot("site6-paramtext");
        ui_denied.clear();
        check(!has(s6, "guest-read-refused") && has(s6, "\"liveReason\":\"paramtext-unreadable\""),
              "site 6: denied DAStrings master yields paramtext-unreadable without aborting snapshot");

        // Site 7: focused TERecord denied -> no-length-source, no abort.
        ui_denied = {{0x6510, 4}};
        std::string s7 = serialize_snapshot("site7-terec");
        ui_denied.clear();
        check(!has(s7, "guest-read-refused") && has(s7, "\"liveReason\":\"no-length-source\""),
              "site 7: denied TERecord fails closed to no-length-source without aborting snapshot");

        // Site 8a: DITL walk denied -> empty/partial items array, valid JSON, no abort.
        ui_denied = {{0x4512, 14}};
        std::string s8 = serialize_snapshot("site8-ditl");
        ui_denied.clear();
        check(!has(s8, "guest-read-refused") && has(s8, "\"title\":\"Save\"") && has(s8, "\"items\":[],\"itemsIncomplete\":true"),
              "site 8a: denied DITL item closes items array cleanly without aborting snapshot");

        // Site 8b: kDlgDefItem (+0xA8) bounds past 0xA0 (both end-of-RAM truncation and ui_denied).
        const uint32 W_EDGE = RAMSize - 0xA4; // 0xA4 bytes available: covers WindowRecord 0xA0, excludes +0xA8!
        std::vector<uint8> saved_edge(0xA4);
        memcpy(saved_edge.data(), MOCK_RAM + W_EDGE, 0xA4);
        memset(MOCK_RAM + W_EDGE, 0, 0xA4);
        w16(W_EDGE + kWinKind, 2);
        w8(W_EDGE + kWinVisible, 1);
        w8(W_EDGE + kWinDefProc, 1);
        w32(W_EDGE + kWinStruc, 0x4200);
        w32(W_EDGE + kWinCont, 0x4300);
        w32(W_EDGE + kWinTitleH, 0x4400);
        w32(W_EDGE + kDlgItems, 0x4500);
        w32(kWindowList, W_EDGE);
        std::string s8b = serialize_snapshot("site8-edge-defitem");
        check(!has(s8b, "guest-read-refused") && has(s8b, "\"defaultItem\":0,"),
              "site 8b: DialogRecord at RAMSize - 0xA4 clamps defaultItem to 0 without OOB read");
        memcpy(MOCK_RAM + W_EDGE, saved_edge.data(), 0xA4);

        w32(kWindowList, 0x4000);
        ui_denied = {{0x4000 + kDlgDefItem, 2}};
        std::string s8c = serialize_snapshot("site8-denied-defitem");
        ui_denied.clear();
        check(!has(s8c, "guest-read-refused") && has(s8c, "\"defaultItem\":0,"),
              "site 8c: denied kDlgDefItem (+0xA8) clamps defaultItem to 0 without aborting snapshot");

        // Site 9 & MenuList MM header bounds:
        // 9a: denied MenuInfo in menu bar -> stops menu walk without aborting snapshot.
        ui_denied = {{0x5210, 0x0F}};
        std::string s9a = serialize_snapshot("site9-menuinfo");
        ui_denied.clear();
        check(!has(s9a, "guest-read-refused") && has(s9a, "\"id\":1,") && !has(s9a, "\"id\":2,") &&
              has(s9a, "\"windows\":["),
              "site 9a: denied MenuInfo stops menu walk cleanly without aborting snapshot");

        // 9b: out-of-bounds MenuList handle (no room in MM block for HMenuBarHeader) ignores adjacent heap bytes.
        const uint32 savedMenuList = ReadMacInt32(0x0A1C);
        w32(0x0A1C, 0x60000);
        w32(0x6010C, 0x61200);     // restore bar[1] MenuHandle after earlier bar-bad-handle test
        w32(0x60100 - 12, 0x80000000u);
        w32(0x60100 - 8, 12u + 18u); // logical = 6 + 12 (bar only; adjacent 0x60112 has lastHMenu=6 + submenu!)
        std::string s9b = serialize_snapshot("site9-mm-tight");
        check(has(s9b, "\"id\":2,") && has(s9b, "\"submenus\":[]"),
              "site 9b: MenuList MM logical size blocks out-of-handle-bounds HMenuBarHeader read");

        // 9c: denied MM header [lp - 12] fails closed to empty submenus without aborting snapshot.
        w32(0x60100 - 8, 12u + 30u);
        ui_denied = {{0x60100 - 12, 4}};
        std::string s9c = serialize_snapshot("site9-mm-denied");
        ui_denied.clear();
        check(!has(s9c, "guest-read-refused") && has(s9c, "\"submenus\":[]") && has(s9c, "\"windows\":["),
              "site 9c: denied MenuList MM header yields empty submenus without aborting snapshot");
        w32(0x0A1C, savedMenuList);

        // Core low-mem global must STILL fail closed!
        ui_denied = {{kTicks, 4}};
        std::string sCore = serialize_snapshot("core-fail-closed");
        ui_denied.clear();
        check(has(sCore, "\"snapshotStatus\":\"UNAVAILABLE\"") &&
              has(sCore, "\"snapshotReason\":\"guest-read-refused\""),
              "core low-memory global kTicks still fails snapshot closed");

        w32(kWindowList, savedWL);

        // RPC_METHOD_UI_SNAPSHOT option parity & backward compatibility:
        // 1. Malformed JSON options rejected with invalid-request without touching mailbox/CPU.
        ns_ui_snapshot_set_wake_hook(nullptr);
        for (const char *bad_rpc : {
                "{\"nonce\":\"x\",\"processes\":\"census-v1\",\"ownership\":\"foreground-v1\"}",
                "{\"nonce\":\"x\",\"dialogText\":\"static-v1\"}",
                "{\"nonce\":\"x\",\"contractPhase\":\"wp3-stage1-v1\"}",
                "{\"nonce\":\"x\\\\y\",\"processes\":\"census-v1\"}",
                "{\"nonce\":\"x\",\"unknown\":1}"}) {
            std::string bad_r = ns_ui_snapshot_rpc(bad_rpc, 100);
            check(has(bad_r, "\"snapshotReason\":\"invalid-request\""),
                  "malformed RPC JSON request returns invalid-request");
        }

        // 1b. Default RPC timeouts: plain/invalid -> 1000 ms; idle-requiring options
        // (processes:census-v1 and ownership:foreground-v1) -> 3500 ms.
        check(ns_ui_snapshot_rpc_default_timeout_ms("") == 1000u &&
              ns_ui_snapshot_rpc_default_timeout_ms("plain-nonce") == 1000u &&
              ns_ui_snapshot_rpc_default_timeout_ms("{\"nonce\":\"n\",\"backends\":[\"A\"]}") == 1000u &&
              ns_ui_snapshot_rpc_default_timeout_ms("{\"nonce\":\"n\",\"unknown\":1}") == 1000u &&
              ns_ui_snapshot_rpc_default_timeout_ms("{\"nonce\":\"n\",\"processes\":\"census-v1\"}") == 3500u &&
              ns_ui_snapshot_rpc_default_timeout_ms("{\"nonce\":\"n\",\"ownership\":\"foreground-v1\"}") == 3500u,
              "default RPC timeout gives 3500 ms to both census-v1 and foreground-v1 and 1000 ms to plain");

        // 2. Optioned RPC requests stay Pending across check_spcflags (idle_seam=false) and complete
        //    at OP_IDLE_TIME (idle_seam=true), including foreground deferral via defer_to_pending().
        std::atomic<bool> rpc_stop{false};
        std::atomic<int> spcflags_polls{0};
        std::atomic<int> idle_polls{0};
        std::atomic<bool> allow_idle{false};
        std::atomic<bool> provide_idle_cbs{true};
        static std::atomic<int> rpc_census_calls{0};
        static std::atomic<int> rpc_fg_calls{0};
        static std::atomic<bool> fg_defer_once{false};

        rpc_census_calls.store(0, std::memory_order_release);
        rpc_fg_calls.store(0, std::memory_order_release);
        auto rpc_census = [](const std::string &nonce) -> std::string {
            rpc_census_calls.fetch_add(1, std::memory_order_relaxed);
            return "{\"schemaVersion\":1,\"nonce\":\"" + nonce + "\",\"complete\":true,\"processes\":[]}";
        };
        auto rpc_fg = [](const ns_ui_foreground::Serializer &ser) -> ns_ui_foreground::Capture {
            rpc_fg_calls.fetch_add(1, std::memory_order_relaxed);
            ns_ui_foreground::Capture c;
            if (fg_defer_once.exchange(false, std::memory_order_acq_rel)) {
                c.state = ns_ui_foreground::State::defer;
                c.reason = "background-context";
                return c;
            }
            c.state = ns_ui_foreground::State::qualified;
            c.reason = "stable-foreground";
            c.snapshot = ser();
            return c;
        };

        ns_ui_snapshot_set_wake_hook([]() -> bool { return true; });
        std::thread rpc_cpu([&]() {
            ns_wp3_phase::bind_cpu_owner();
            while (!rpc_stop.load(std::memory_order_acquire)) {
                if (ns_ui_snapshot_mailbox_pending()) {
                    // Simulate check_spcflags (idle_seam=false): refuses optioned requests.
                    ns_ui_snapshot_mailbox_service();
                    spcflags_polls.fetch_add(1, std::memory_order_relaxed);
                    if (allow_idle.load(std::memory_order_acquire) && ns_ui_snapshot_mailbox_pending()) {
                        const bool has_cb = provide_idle_cbs.load(std::memory_order_acquire);
                        ns_ui_snapshot_mailbox_service_idle(
                            has_cb ? +rpc_census : nullptr,
                            has_cb ? +rpc_fg : nullptr,
                            nullptr);
                        idle_polls.fetch_add(1, std::memory_order_relaxed);
                    }
                }
                usleep(500);
            }
        });

        // 0-arg and plain-nonce continue to be serviced immediately on check_spcflags (allow_idle=false)!
        std::string r_zero = ns_ui_snapshot_rpc("", 1000);
        std::string r_plain = ns_ui_snapshot_rpc("legacy-plain-nonce", 1000);
        check(has(r_zero, "\"nonce\":\"rpc-") && has(r_zero, "\"windows\":[") &&
              !has(r_zero, "processCensus") && !has(r_zero, "uiOwnership"),
              "0-arg RPC request works on check_spcflags without idle seam");
        check(has(r_plain, "\"nonce\":\"legacy-plain-nonce\"") && has(r_plain, "\"windows\":["),
              "plain-nonce RPC request works on check_spcflags without idle seam");

        // processes:"census-v1" must wait for idle seam when allow_idle=false, then complete once allow_idle=true.
        setenv("NS_UI_PROCESS_CENSUS", "1", 1);
        std::string r_cens_wait = ns_ui_snapshot_rpc("{\"nonce\":\"cens-wait\",\"processes\":\"census-v1\"}", 40);
        check(has(r_cens_wait, "\"snapshotReason\":\"snapshot-timeout\""),
              "optioned processes RPC request is NOT claimed by check_spcflags (idle_seam=false)");

        allow_idle.store(true, std::memory_order_release);
        // Unarmed RPC census-v1 returns UNAVAILABLE reason=disabled without invoking guest provider.
        unsetenv("NS_UI_PROCESS_CENSUS");
        std::string r_cens_off = ns_ui_snapshot_rpc("{\"nonce\":\"cens-off\",\"processes\":\"census-v1\"}", 1000);
        check(has(r_cens_off, "\"nonce\":\"cens-off\"") &&
              has(r_cens_off, "\"processCensus\":{\"schemaVersion\":1,\"source\":\"ProcessManager\",\"nonce\":\"cens-off\",\"status\":\"UNAVAILABLE\",\"complete\":false,\"reason\":\"disabled\"}") &&
              rpc_census_calls.load(std::memory_order_relaxed) == 0,
              "unarmed census-v1 RPC returns disabled without invoking guest provider");

        // Armed pre-READY (no idle provider) returns UNAVAILABLE reason=no-idle-provider.
        setenv("NS_UI_PROCESS_CENSUS", "1", 1);
        provide_idle_cbs.store(false, std::memory_order_release);
        std::string r_cens_no_prov = ns_ui_snapshot_rpc("{\"nonce\":\"cens-noprov\",\"processes\":\"census-v1\"}", 1000);
        check(has(r_cens_no_prov, "\"reason\":\"no-idle-provider\"") &&
              rpc_census_calls.load(std::memory_order_relaxed) == 0,
              "pre-READY census-v1 RPC returns no-idle-provider without invoking guest provider");
        provide_idle_cbs.store(true, std::memory_order_release);

        std::string r_cens_ok = ns_ui_snapshot_rpc("{\"nonce\":\"cens-ok\",\"processes\":\"census-v1\"}", 1000);
        check(has(r_cens_ok, "\"nonce\":\"cens-ok\"") &&
              has(r_cens_ok, "\"processCensus\":{\"schemaVersion\":1,\"nonce\":\"cens-ok\",\"complete\":true") &&
              rpc_census_calls.load(std::memory_order_relaxed) == 1,
              "optioned processes RPC request succeeds via OP_IDLE_TIME seam");
        std::string r_cens_auto = ns_ui_snapshot_rpc("{\"processes\":\"census-v1\"}", 1000);
        check(has(r_cens_auto, "\"nonce\":\"rpc-") && has(r_cens_auto, "\"processCensus\":") &&
              rpc_census_calls.load(std::memory_order_relaxed) == 2,
              "optioned RPC JSON without explicit nonce auto-generates sequence nonce");
        unsetenv("NS_UI_PROCESS_CENSUS");

        // Unarmed foreground-v1 RPC returns UNAVAILABLE reason=disabled without invoking guest provider.
        unsetenv("NS_UI_FOREGROUND_SNAPSHOT");
        std::string r_fg_off = ns_ui_snapshot_rpc("{\"nonce\":\"fg-off\",\"ownership\":\"foreground-v1\"}", 1000);
        check(has(r_fg_off, "\"uiOwnership\":{\"schemaVersion\":1,\"source\":\"ProcessManager\",\"nonce\":\"fg-off\",\"status\":\"UNAVAILABLE\",\"reason\":\"disabled\"") &&
              rpc_fg_calls.load(std::memory_order_relaxed) == 0,
              "unarmed foreground-v1 RPC returns disabled without invoking guest provider");

        // ownership:"foreground-v1" + dialogText + contractPhase with deferral -> defer_to_pending -> qualified.
        setenv("NS_UI_FOREGROUND_SNAPSHOT", "1", 1);
        fg_defer_once.store(true, std::memory_order_release);
        std::string r_fg = ns_ui_snapshot_rpc(
            "{\"nonce\":\"fg-rpc\",\"ownership\":\"foreground-v1\",\"dialogText\":\"static-v1\",\"contractPhase\":\"wp3-stage1-v1\"}",
            2000);
        check(has(r_fg, "\"nonce\":\"fg-rpc\"") &&
              has(r_fg, "\"uiOwnership\":{\"schemaVersion\":1,\"source\":\"ProcessManager\",\"nonce\":\"fg-rpc\",\"status\":\"QUALIFIED\"") &&
              has(r_fg, "\"dialogText\":{") &&
              has(r_fg, "\"contractPhase\":") &&
              rpc_fg_calls.load(std::memory_order_relaxed) == 2,
              "optioned foreground RPC defers via defer_to_pending() and fulfills with dialogText + contractPhase");
        unsetenv("NS_UI_FOREGROUND_SNAPSHOT");

        rpc_stop.store(true, std::memory_order_release);
        rpc_cpu.join();
        ns_ui_snapshot_set_wake_hook(nullptr);
    }

    // === #3734: CurApName ($0910) advisory frontApp serialization + fail-closed guards ===
    {
        const uint32 savedLen = ReadMacInt8(kCurApName);
        uint8 savedBytes[32];
        memcpy(savedBytes, MOCK_RAM + kCurApName, 32);

        // 1. Valid ASCII Str31 ("Finder") + max 31-byte Str31
        wpstr(kCurApName, "Finder");
        check(has(serialize_snapshot("front-ascii"), "\"frontApp\":\"Finder\""),
              "frontApp reads valid ASCII Str31 at $0910");

        const char *max31 = "1234567890123456789012345678901";
        wpstr(kCurApName, max31);
        check(has(serialize_snapshot("front-max31"), "\"frontApp\":\"1234567890123456789012345678901\""),
              "frontApp accepts max-length 31-byte Str31");

        // 2. Valid MacRoman Str31 (0x8E = e-acute, 0xAA = TM) -> UTF-8
        w8(kCurApName, 4);
        w8(kCurApName + 1, 'A');
        w8(kCurApName + 2, 0x8E);
        w8(kCurApName + 3, 'p');
        w8(kCurApName + 4, 0xAA);
        check(has(serialize_snapshot("front-macroman"), "\"frontApp\":\"A\xC3\xA9p\xE2\x84\xA2\""),
              "frontApp decodes MacRoman bytes to UTF-8");

        // 3. Control byte c < 32 anywhere in payload -> fail closed as null
        wpstr(kCurApName, "Find\x01r");
        check(has(serialize_snapshot("front-ctrl-low"), "\"frontApp\":null"),
              "frontApp rejects control byte < 32 as null");
        wpstr(kCurApName, "Find\rr");
        check(has(serialize_snapshot("front-ctrl-cr"), "\"frontApp\":null"),
              "frontApp rejects CR (< 32) as null");

        // 4. Empty Str31 (len == 0) -> null
        w8(kCurApName, 0);
        check(has(serialize_snapshot("front-empty"), "\"frontApp\":null"),
              "frontApp rejects len == 0 as null");

        // 5. Oversized Str31 (len > 31) -> null
        w8(kCurApName, 32);
        w8(kCurApName + 1, 'X');
        check(has(serialize_snapshot("front-over31"), "\"frontApp\":null"),
              "frontApp rejects len == 32 (> 31) as null");
        w8(kCurApName, 255);
        check(has(serialize_snapshot("front-255"), "\"frontApp\":null"),
              "frontApp rejects len == 255 (> 31) as null");

        // 6. Unmapped / denied $0910 fails only frontApp closed without aborting snapshot
        wpstr(kCurApName, "SimpleText");
        ui_denied = {{kCurApName, 1}};
        std::string denied_head = serialize_snapshot("front-denied-head");
        ui_denied.clear();
        check(has(denied_head, "\"frontApp\":null") && has(denied_head, "\"windows\":["),
              "denied $0910 length byte yields frontApp:null without aborting snapshot");

        ui_denied = {{kCurApName + 3, 2}};
        std::string denied_tail = serialize_snapshot("front-denied-tail");
        ui_denied.clear();
        check(has(denied_tail, "\"frontApp\":null") && has(denied_tail, "\"windows\":["),
              "denied $0910 payload byte yields frontApp:null without aborting snapshot");

        RAMBase = 0x1000;
        std::string unmapped_out = "sentinel";
        check(!read_cur_ap_name_utf8(unmapped_out) && unmapped_out == "sentinel",
              "unmapped $0910 fails guest_ptr_ok closed without touching out");
        RAMBase = 0;

        memcpy(MOCK_RAM + kCurApName, savedBytes, 32);
        (void)savedLen;
    }

    if (failures == 0) printf("ui_introspect_serialize: ALL OK\n");
    return failures ? 1 : 0;
}
