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
#include <cstring>
#include <string>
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
static bool inside_foreground=false;
static bool foreground_background = false, foreground_replace = false, foreground_late = false;
static ns_ui_foreground::Capture fake_foreground(const ns_ui_foreground::Serializer &serialize) {
    ++foreground_calls;
    ns_ui_foreground::Capture c;
    c.state = foreground_background ? ns_ui_foreground::State::defer : ns_ui_foreground::State::qualified;
    c.reason = foreground_background ? "background-context" : "stable-foreground";
    if (!foreground_background) {inside_foreground=true;c.snapshot = serialize();inside_foreground=false;}
    if (foreground_late) usleep(2600000);
    if (foreground_replace)
        write_atomic(census_dir, "ns_ui.req", "{\"nonce\":\"replacement\",\"ownership\":\"foreground-v1\"}");
    ui_introspect_service(nullptr, fake_foreground); // nested service must not re-enter
    return c;
}


static unsigned dialog_calls=0;
static bool mutate_inventory=false;
static bool compare_during_dialog = false;
static std::vector<unsigned> expected_indices{6,7};
static std::string dialog_provider(uint32_t w,const std::vector<unsigned> &indices,const std::string &nonce) {
    ++dialog_calls;check(inside_foreground,"provider inside whole foreground bracket");
    check(w==0x4000 && indices==expected_indices,"actual disabled static inventory selected");
    if(mutate_inventory) w8(0x600e,0); // first item's authored byte changes
    if (compare_during_dialog)
        ns_wp3_phase::compare(NS_CT_FORGE_COPY_IPL_DEC, 0x5000, 0x1070, 0x2070, 1, 1);
    ui_introspect_service(nullptr,fake_foreground,dialog_provider);
    return "{\"source\":\"GetDialogItemText\",\"nonce\":\""+nonce+"\",\"status\":\"TEST_ONLY\"}";
}
int main() {
    RAMSize=0x100000;std::vector<uint8> ram(RAMSize,0);MOCK_RAM=ram.data();
    wrect(0x834,0,0,480,640);w32(0x9d6,0x4000);w16(0x406c,2);w8(0x406e,1);w8(0x406f,1);
    w32(0x409c,0x5000);w32(0x5000,0x6000);w16(0x6000,6);
    uint32 p=0x6002;
    for(unsigned i=1;i<=7;++i) {w8(p+12,i>=6?136:4);w8(p+13,0);p+=14;}
    char path[]="/tmp/dialog-text-transport-XXXXXX";check(mkdtemp(path)!=nullptr,"private test directory");census_dir=path;setenv("NS_UI_DUMP_DIR",path,1);setenv("NS_UI_FOREGROUND_SNAPSHOT","1",1);
    auto request=[](const std::string &body){write_atomic(census_dir,"ns_ui.req",body);ui_introspect_service(nullptr,fake_foreground,dialog_provider);};
    setenv("NS_UI_DIALOG_TEXT","1",1);
    request("{\"nonce\":\"ordinary\"}");check(dialog_calls==0,"ordinary does no guest Dialog work");
    request("{\"nonce\":\"foreground\",\"ownership\":\"foreground-v1\"}");check(dialog_calls==0,"foreground-only unchanged");
    unsetenv("NS_UI_DIALOG_TEXT");request("{\"nonce\":\"disabled\",\"ownership\":\"foreground-v1\",\"dialogText\":\"static-v1\"}");check(dialog_calls==0,"optional gate required");
    setenv("NS_UI_DIALOG_TEXT","1",1);
    request("{\"nonce\":\"enabled\",\"ownership\":\"foreground-v1\",\"dialogText\":\"static-v1\"}");check(dialog_calls==1,"optional producer reached exactly once/no nested reentry");check(has(read_file(census_dir+"/ns_ui.A.json"),"TEST_ONLY"),"new receipt appended");
    request("{\"nonce\":\"badvariant\",\"ownership\":\"foreground-v1\",\"dialogText\":\"other\"}");check(dialog_calls==1,"bad optional variant refused before provider");
    request("{\"nonce\":\"duplicate\",\"ownership\":\"foreground-v1\",\"dialogText\":\"static-v1\",\"dialogText\":\"static-v1\"}");check(dialog_calls==1,"duplicate request key refused");
    mutate_inventory=true;request("{\"nonce\":\"mutated\",\"ownership\":\"foreground-v1\",\"dialogText\":\"static-v1\"}");check(dialog_calls==2 && has(read_file(census_dir+"/ns_ui.A.json"),"dialog-inventory-changed"),"changed inventory refuses all text");mutate_inventory=false;
    // #3643: a HideDialogItem'd static item (local left >= 16384) is not
    // selected; the boundary item at 16383 still is, and with every static
    // item hidden the provider is never reached. Item 7's left is at 0x605c.
    w16(0x605c,16384+318);expected_indices={6};
    request("{\"nonce\":\"hidden\",\"ownership\":\"foreground-v1\",\"dialogText\":\"static-v1\"}");check(dialog_calls==3 && has(read_file(census_dir+"/ns_ui.A.json"),"TEST_ONLY"),"hidden static item skipped, visible one still selected");
    w16(0x605c,16383);expected_indices={6,7};
    request("{\"nonce\":\"boundary\",\"ownership\":\"foreground-v1\",\"dialogText\":\"static-v1\"}");check(dialog_calls==4,"left 16383 is not the hidden convention");
    // The DITL left is a signed int16: a visible item left of the dialog's origin
    // (0xC000 = -16384) must not read as 49152 and be skipped as hidden.
    w16(0x605c,0xC000);
    request("{\"nonce\":\"negative\",\"ownership\":\"foreground-v1\",\"dialogText\":\"static-v1\"}");check(dialog_calls==5,"negative left is selected, not hidden");
    w16(0x604e,16384);w16(0x605c,16702);
    request("{\"nonce\":\"allhidden\",\"ownership\":\"foreground-v1\",\"dialogText\":\"static-v1\"}");check(dialog_calls==5 && has(read_file(census_dir+"/ns_ui.A.json"),"front-dialog-or-items-unavailable"),"all static items hidden never reaches the provider");
    w16(0x604e,0);w16(0x605c,0);dialog_calls=2; // restore the count the later checks expect
    ui_denied.push_back({0x6002,14});request("{\"nonce\":\"unreadable\",\"ownership\":\"foreground-v1\",\"dialogText\":\"static-v1\"}");check(dialog_calls==2,"unavailable snapshot never executes optional provider");ui_denied.clear();

    setenv("NS_CONTRACT_TRIPWIRE", "1", 1);
    ns_contract_tripwire_init();
    unsetenv("NS_CONTRACT_TRIPWIRE");
    ns_wp3_phase::bind_cpu_owner();
    const auto reply = [&]() { return read_file(census_dir + "/ns_ui.A.json"); };
    const auto done = [&]() { return read_file(census_dir + "/ns_ui.done"); };
    const auto combined = [](const char *nonce, const char *extra = "") {
        return std::string("{\"dialogText\":\"static-v1\",\"ownership\":\"foreground-v1\",") +
               "\"contractPhase\":\"wp3-stage1-v1\",\"nonce\":\"" + nonce + "\"" + extra + "}";
    };
    compare_during_dialog = true;
    request(combined("both"));
    compare_during_dialog = false;
    const std::string paired = reply();
    check(dialog_calls == 3 && done() == "{\"nonce\":\"both\"}" &&
          has(paired, "\"backend\":\"A\",\"nonce\":\"both\"") &&
          has(paired, "\"dialogText\":{\"source\":\"GetDialogItemText\",\"nonce\":\"both\",\"status\":\"TEST_ONLY\"}") &&
          has(paired, "\"uiOwnership\":{\"schemaVersion\":1,\"source\":\"ProcessManager\",\"nonce\":\"both\",\"status\":\"QUALIFIED\"") &&
          has(paired, "\"contractPhase\":{\"version\":1,\"status\":\"captured\"") &&
          has(paired, "\"dec\":{\"hits\":0,\"equal\":0,\"differ\":0,\"live\":null,\"forge\":null") &&
          ns_ct_state().c[NS_CT_FORGE_COPY_IPL_DEC].hits == 1,
          "one nonce binds both options and phase is sampled before dialog provider work");

    const unsigned calls_before_invalid = foreground_calls;
    request(combined("duplicate-dialog", ",\"dialogText\":\"static-v1\""));
    request(combined("duplicate-phase", ",\"contractPhase\":\"wp3-stage1-v1\""));
    check(foreground_calls == calls_before_invalid && dialog_calls == 3 &&
          reply() == paired && done() == "{\"nonce\":\"both\"}",
          "either duplicate in a combined request refuses before foreground work or publication");
    std::string census_nonce;
    check(!census_request_nonce("{\"nonce\":\"census\",\"processes\":\"census-v1\","
                               "\"dialogText\":\"static-v1\"}", census_nonce) &&
          !census_request_nonce("{\"nonce\":\"census\",\"processes\":\"census-v1\","
                               "\"contractPhase\":\"wp3-stage1-v1\"}", census_nonce),
          "census cannot request either foreground option");

    unsetenv("NS_UI_DIALOG_TEXT");
    request(combined("dialog-disabled"));
    check(dialog_calls == 3 && done() == "{\"nonce\":\"dialog-disabled\"}" &&
          has(reply(), "\"reason\":\"disabled\"") &&
          has(reply(), "\"contractPhase\":{\"version\":1,\"status\":\"captured\""),
          "combined request preserves the independent dialog launch gate");
    setenv("NS_UI_DIALOG_TEXT", "1", 1);
    foreground_late = true;
    request(combined("late-pair"));
    check(dialog_calls == 4 && done() == "{\"nonce\":\"late-pair\"}" &&
          has(reply(), "\"reason\":\"foreground-budget\"") && !has(reply(), "\"dialogText\"") &&
          has(reply(), "\"reason\":\"foreground-unqualified\""),
          "a late foreground callback cannot publish either optional capture");

    for(auto name:{"ns_ui.req",".ns_ui.req.consumed","ns_ui.done","ns_ui.A.json"})unlink((census_dir+"/"+name).c_str());rmdir(census_dir.c_str());
    std::printf("dialog-text transport: %s\n",failures?"FAIL":"ALL OK");return failures?1:0;
}
