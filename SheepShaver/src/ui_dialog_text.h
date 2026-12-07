// Explicit CPU-idle Dialog Manager observation; never upgrades authored DITL text.
#ifndef NS_UI_DIALOG_TEXT_H
#define NS_UI_DIALOG_TEXT_H
#include "process_census.h"
#include <array>
#include <cstring>
#include <vector>
namespace ns_ui_dialog_text {
using ns_process_census::PSN;
struct Item {
    unsigned index = 0;
    uint16_t type = 0;
    uint32_t handle = 0;
    std::array<int16_t,4> rect{};
    bool operator==(const Item &b) const {
        return index == b.index && type == b.type && handle == b.handle && rect == b.rect;
    }
};
struct Text { Item item; uint32_t extent = 0; std::string bytes; };
struct Result {
    bool complete = false;
    const char *reason = "unattempted";
    uint32_t window = 0;
    PSN current_before, front_before, front_after, current_after;
    std::vector<Text> texts;
    std::string calls = "[]";
    ns_process_census::GuestBufferReceipt buffer;
};
struct API {
    virtual ~API() = default;
    virtual bool allocate() = 0;
    virtual bool dialog(uint32_t) = 0;
    virtual bool current(PSN &) = 0;
    virtual bool front(PSN &) = 0;
    virtual bool item(uint32_t, unsigned, Item &) = 0;
    virtual bool size(uint32_t, uint32_t &) = 0;
    virtual bool text(uint32_t, std::string &) = 0;
    virtual std::string evidence() = 0;
    virtual bool finish(ns_process_census::GuestBufferReceipt &) = 0;
};
inline bool literal(const std::string &s) {
    if (s.empty() || s.size() >= 255) return false;
    for (unsigned i=0; i<s.size(); ++i) {
        const unsigned char c=s[i];
        if (c<32 || c==127 || (c=='^' && i+1<s.size() && s[i+1]>='0' && s[i+1]<='3')) return false;
    }
    return true;
}
inline Result capture(API &a, uint32_t window, const std::vector<unsigned> &indices) {
    Result r; r.window=window;
    // This observer is intentionally static-text-only. A userItem result can be
    // a procedure pointer, not a Handle. Never pass it to a Memory Manager trap.
    auto observe=[&]() -> const char * {
        if (!window || indices.empty() || indices.size()>4) return "item-limit-or-window";
        for (unsigned i=0;i<indices.size();++i)
            if (!indices[i] || indices[i]>255 || (i && indices[i]<=indices[i-1])) return "item-index";
        if (!a.allocate()) return "allocation-refused";
        if (!a.dialog(window)) return "dialog-before";
        if (!a.current(r.current_before) || !a.front(r.front_before) ||
            !r.current_before.canonical() || !(r.current_before==r.front_before)) return "identity-before";
        for (unsigned index:indices) {
            Item before, after; uint32_t extent=0, extent_after=0; std::string text;
            if (!a.dialog(window) || !a.item(window,index,before)) return "item-before";
            if ((before.type&0xff7f)!=8 || !before.handle || (before.handle&1) ||
                before.rect[2]<=before.rect[0] || before.rect[3]<=before.rect[1]) return "not-static-text";
            if (!a.size(before.handle,extent) || !extent || extent>=255) return "text-extent";
            // Full Str255 storage is owned even for short strings. Extent equality
            // refuses truncation/unwritten output; no movable data pointer survives
            // any call. An unresolved ParamText token cannot authorize a click.
            if (!a.text(before.handle,text) || text.size()!=extent || !literal(text)) return "text-incomplete";
            if (!a.item(window,index,after) || !(before==after) ||
                !a.size(after.handle,extent_after) || extent_after!=extent || !a.dialog(window)) return "item-changed";
            r.texts.push_back({before,extent,text});
        }
        if (!a.front(r.front_after) || !a.current(r.current_after) ||
            !(r.current_before==r.front_after) || !(r.current_before==r.current_after) || !a.dialog(window)) return "identity-after";
        return "complete-static-text";
    };
    try {
        r.reason=observe();
    } catch (...) {
        // A host allocation/export/serialization exception can leave a NEW
        // confirmed guest allocation owned. Best-effort cleanup must not replace
        // the primary failure or convert an uncertain cleanup into acceptance.
        try { a.finish(r.buffer); } catch (...) {}
        throw;
    }
    r.complete=std::strcmp(r.reason,"complete-static-text")==0;
    // All returned paths finish confirmed allocations. Failure to return from a
    // Toolbox call remains the outer watchdog's wall, never a synthetic success.
    if (!a.finish(r.buffer)) { r.complete=false; r.reason="guest-buffer-refused"; }
    r.calls=a.evidence();
    if (!r.complete) r.texts.clear();
    return r;
}
inline std::string serialize(const Result &r, const std::string &nonce) {
    using namespace ns_process_census;
    std::string j="{\"schemaVersion\":1,\"source\":\"GetDialogItemText\",\"nonce\":"+quoted(nonce)
      +",\"status\":"+quoted(r.complete?"COMPLETE":"UNAVAILABLE")+",\"complete\":"+(r.complete?"true":"false")
      +",\"reason\":"+quoted(r.reason)+",\"windowPtr\":"+quoted("0x"+hex(r.window))
      +",\"currentBefore\":"+psn_json(r.current_before)+",\"frontBefore\":"+psn_json(r.front_before)
      +",\"frontAfter\":"+psn_json(r.front_after)+",\"currentAfter\":"+psn_json(r.current_after)
      +",\"guestBuffer\":"+guest_buffer_json(r.buffer)+",\"apiCalls\":"+r.calls+",\"items\":[";
    for (unsigned i=0;i<r.texts.size();++i) {
        const auto &t=r.texts[i]; if(i)j+=',';
        j+="{\"index\":"+std::to_string(t.item.index)+",\"type\":8,\"handlePtr\":"+quoted("0x"+hex(t.item.handle))
          +",\"rawType\":"+std::to_string(t.item.type)+",\"rectLocal\":["+std::to_string(t.item.rect[0])+","+std::to_string(t.item.rect[1])+","
          +std::to_string(t.item.rect[2])+","+std::to_string(t.item.rect[3])+"]"
          +",\"length\":"+std::to_string(t.bytes.size())+",\"extent\":"+std::to_string(t.extent)
          +",\"complete\":true,\"textHex\":"+quoted(byte_hex(t.bytes))+"}";
    }
    return j+"]}";
}
} // namespace ns_ui_dialog_text
#endif
