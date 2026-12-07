// Read-only readiness for the authentic Power-key dialog. These Toolbox layouts
// match ui_introspect.cpp, but every byte is copied through a fallible typed READ.
// No naked guest pointer, trap, button result or lifecycle witness is synthesized.
#ifndef NS_SHUTDOWN_DIALOG_READY_H
#define NS_SHUTDOWN_DIALOG_READY_H
#include <stdint.h>
#include <string.h>
namespace ns_shutdown {
struct Control {
    uint32_t handle = 0, record = 0;
    uint8_t bytes[296] = {};
    bool operator==(const Control &b) const {
        return handle == b.handle && record == b.record &&
               memcmp(bytes, b.bytes, sizeof(bytes)) == 0;
    }
};
struct Target {
    uint32_t window = 0, items_handle = 0, items = 0;
    uint16_t count = 0, default_item = 0, action_item = 0;
    Control default_control, action_control;
    bool operator==(const Target &b) const {
        return window == b.window && items_handle == b.items_handle && items == b.items &&
               count == b.count && default_item == b.default_item && action_item == b.action_item &&
               default_control == b.default_control && action_control == b.action_control;
    }
};
inline uint32_t be(const uint8_t *p, unsigned n) {
    uint32_t v = 0; while (n--) v = (v << 8) | *p++; return v;
}
inline bool rect_ready(const uint8_t *p) {
    const int16_t t = be(p,2), l = be(p+2,2), b = be(p+4,2), r = be(p+6,2);
    // HideDialogItem shifts left by 16384. A hidden or empty control cannot
    // authorize input even if its handle is allocated and owner is correct.
    return t >= -4096 && l >= -4096 && l < 16384 && b > t && r > l;
}
template<class Read> bool word(Read read, uint32_t a, uint32_t &v) {
    uint8_t b[4]; if (a > UINT32_MAX-3 || !read(a,b,4)) return false;
    v = be(b,4); return true;
}
template<class Read> bool control(Read read, uint32_t handle, uint32_t owner, Control &out, bool require_ready = true) {
    Control c; c.handle = handle;
    if (!handle || !word(read,handle,c.record) || !c.record ||
        c.record > UINT32_MAX-sizeof(c.bytes) || !read(c.record,c.bytes,41)) return false;
    if (be(c.bytes+4,4) != owner) return false;
    if (require_ready && (!rect_ready(c.bytes+8) ||
        !c.bytes[16] || c.bytes[17] == 255)) return false;
    const unsigned len = c.bytes[40];
    if (len && !read(c.record+41,c.bytes+41,len)) return false;
    out = c; return true;
}
// Deliberately supports standard buttons only. Resource controls (type7) and
// localized action titles require their own contract. Unknown titles fail closed
// on every profile, including OldWorld; live compatibility there is unmeasured.
// The English titles exclude unrelated Save/Quit defaults; they do not prove
// universal Shutdown Manager identity or that the guest's 'R' accelerator works.
template<class Read> bool probe(Read read, uint32_t window, uint32_t items_handle,
        int default_item, bool restart, Target &out) {
    Target t; t.window = window; t.items_handle = items_handle;
    if (!window || !items_handle || default_item <= 0 || default_item > 255 ||
        !word(read,items_handle,t.items) || !t.items || t.items > UINT32_MAX-2) return false;
    uint8_t count_bytes[2];
    if (!read(t.items,count_bytes,2)) return false;
    const int count = int(int16_t(be(count_bytes,2)))+1;
    if (count < 1 || count > 255 || default_item > count) return false;
    t.count = count; t.default_item = default_item;
    uint32_t p = t.items+2; unsigned restart_matches = 0;
    for (int i = 1; i <= count; ++i) {
        uint8_t item[270] = {};
        if (p > UINT32_MAX-sizeof(item) || p-t.items > 65536 || !read(p,item,14)) return false;
        const unsigned len = item[13], extent = 14+len+(len&1);
        // Complete payload/padding admission also rejects a half-constructed list.
        if (extent > 14 && !read(p+14,item+14,extent-14)) return false;
        const bool button = item[12] == 4 && rect_ready(item+4);
        Control c;
        if (i == default_item) {
            if (!button || !control(read,be(item,4),window,c)) return false;
            t.default_control = c;
            if (!restart) {
                // Return activates the default, so a nondefault Shut Down button
                // cannot qualify another default control for automatic input.
                const bool shutdown_title = c.bytes[40] == 9 &&
                    memcmp(c.bytes+41,"Shut Down",9) == 0;
                if (!shutdown_title) return false;
                t.action_item=i; t.action_control=c;
            }
        }
        if (restart && button) {
            if (!control(read,be(item,4),window,c,false)) return false;
            if (c.bytes[40] == 7 && memcmp(c.bytes+41,"Restart",7) == 0) {
                if (!rect_ready(c.bytes+8) || !c.bytes[16] || c.bytes[17] == 255) return false;
                ++restart_matches; t.action_item=i; t.action_control=c;
            }
        }
        p += extent;
    }
    if (restart && restart_matches != 1) return false;
    out = t; return true;
}
struct Dwell {
    bool active = false;
    Target target;
    uint32_t first = 0, last = 0, samples = 0;
    void reset() { active=false; samples=0; }
    bool observe(const Target &next, uint32_t ticks) {
        // Unsigned subtraction admits natural TickCount wrap. A backwards/reset
        // discontinuity (> half the clock range) starts a fresh dwell instead.
        if (!active || !(target == next) || uint32_t(ticks-last) > 0x7fffffffU) {
            active=true; target=next; first=last=ticks; samples=1; return false;
        }
        if (ticks != last) { ++samples; last=ticks; }
        return samples >= 2 && uint32_t(ticks-first) >= 30;
    }
};
}
#endif
