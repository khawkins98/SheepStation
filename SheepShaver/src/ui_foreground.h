// Foreground qualification for a requested Backend A snapshot. The ordinary
// serializer stays query-free; only the CPU-owned idle adapter supplies this API.
#ifndef NS_UI_FOREGROUND_H
#define NS_UI_FOREGROUND_H
#include "process_census.h"
#include <functional>

namespace ns_ui_foreground {
using namespace ns_process_census;
using Serializer = std::function<std::string()>;
enum class State { unavailable, defer, qualified };
struct Capture {
    State state = State::unavailable;
    const char *reason = "unattempted";
    PSN current_before, front_before, current_after, front_after;
    int16_t current_before_err = unattempted, front_before_err = unattempted;
    int16_t current_after_err = unattempted, front_after_err = unattempted;
    int16_t info_err = unattempted;
    uint32_t ticks_begin = 0, ticks_end = 0;
    Process process;
    GuestBufferReceipt buffer;
    std::string snapshot;
};

inline Capture capture(API &api, const Serializer &serialize) {
    Capture r;
    r.ticks_begin = api.ticks();
    r.current_before_err = api.current(r.current_before);
    if (r.current_before_err || !r.current_before.canonical()) {
        r.reason = "current-before-unavailable"; return r;
    }
    r.front_before_err = api.front(r.front_before);
    if (r.front_before_err || !r.front_before.canonical()) {
        r.reason = "front-before-unavailable"; return r;
    }
    if (!(r.current_before == r.front_before)) {
        r.state = State::defer; r.reason = "background-context"; return r;
    }
    bool valid = false;
    r.info_err = api.info(r.current_before, r.process, valid);
    if (r.info_err || !valid || !(r.process.psn == r.current_before)) {
        r.reason = "identity-unavailable"; return r;
    }
    r.snapshot = serialize();
    r.front_after_err = api.front(r.front_after);
    r.current_after_err = api.current(r.current_after);
    r.ticks_end = api.ticks();
    if (r.front_after_err || r.current_after_err || !r.front_after.canonical() ||
            !r.current_after.canonical()) {
        r.snapshot.clear(); r.reason = "identity-after-unavailable"; return r;
    }
    // Backend A walks process-switched low memory. A Finder menu observed at a
    // background Finder idle cannot authorize keys to frontmost SimpleText.
    // Bracket the walk with matching authentic identities. This is a bounded
    // stability witness, not an atomic OS snapshot or a promise about later input.
    if (!(r.current_before == r.current_after) || !(r.current_before == r.front_after)) {
        r.snapshot.clear(); r.state = State::defer; r.reason = "identity-changed"; return r;
    }
    r.state = State::qualified; r.reason = "stable-foreground";
    return r;
}

inline std::string evidence(const Capture &r, const std::string &nonce) {
    const char *status = r.state == State::qualified ? "QUALIFIED" :
                         r.state == State::defer ? "UNQUALIFIED" : "UNAVAILABLE";
    auto control = [](const PSN &p, int16_t err) {
        return "{\"psn\":" + psn_json(p) + ",\"err\":" + error_json(err) + "}";
    };
    return "{\"schemaVersion\":1,\"source\":\"ProcessManager\",\"nonce\":" + quoted(nonce)
        + ",\"status\":" + quoted(status) + ",\"reason\":" + quoted(r.reason)
        + ",\"ticksBegin\":" + std::to_string(r.ticks_begin)
        + ",\"ticksEnd\":" + std::to_string(r.ticks_end)
        + ",\"currentBefore\":" + control(r.current_before, r.current_before_err)
        + ",\"frontBefore\":" + control(r.front_before, r.front_before_err)
        + ",\"currentAfter\":" + control(r.current_after, r.current_after_err)
        + ",\"frontAfter\":" + control(r.front_after, r.front_after_err)
        + ",\"infoErr\":" + error_json(r.info_err)
        + ",\"process\":" + (r.info_err == 0 ? process_json(r.process) : "null")
        + ",\"guestBuffer\":" + guest_buffer_json(r.buffer) + "}";
}
} // namespace ns_ui_foreground
#endif
