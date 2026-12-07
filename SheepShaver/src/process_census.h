// Opt-in Process Manager observation. No process-list offsets or invented entries.
// The guest adapter and the offline fixture share this bounded, fail-closed walk.
#ifndef NS_PROCESS_CENSUS_H
#define NS_PROCESS_CENSUS_H

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>
#include "ui_introspect_text.h"

namespace ns_process_census {
constexpr int16_t unattempted = -32768;
constexpr int16_t proc_not_found = -600;
constexpr unsigned process_limit = 64;
struct PSN {
    uint32_t high = 0, low = 0;
    bool operator==(const PSN &p) const { return high == p.high && low == p.low; }
    bool canonical() const { return high != 0 || low > 2; }
    bool none() const { return high == 0 && low == 0; }
};
struct Process {
    PSN psn;
    std::string name, file_name; // original MacRoman bytes, not host names
    uint32_t type = 0, signature = 0, launch_date = 0, parent_id = 0;
    int16_t volume = 0;
};
struct API {
    virtual ~API() = default;
    virtual uint32_t ticks() = 0;
    virtual int16_t current(PSN &) = 0;
    virtual int16_t front(PSN &) = 0;
    virtual int16_t next(PSN &) = 0;
    // valid distinguishes a noErr with corrupt/unwritten output from a real record.
    virtual int16_t info(const PSN &, Process &, bool &valid) = 0;
};
// Optional ownership evidence for the full guest-buffer path. Defaults cannot
// authorize completeness: the adapter fills these only after real guest returns.
struct GuestBufferReceipt {
    bool selected = false, allocation_returned = false, span_ok = false;
    bool disposal_attempted = false, disposal_returned = false, guards_valid = false;
    uint32_t ptr = 0, size = 0;
    int16_t alloc_err = unattempted, dispose_err = unattempted;
    unsigned query_calls = 0, export_chunks = 0;
    // Defaults stay true so callers filling dserr_before/dserr_after directly keep
    // legacy encoding; GuestFullAPI sets them from the VM-aware read result.
    bool dserr_before_readable = true, dserr_after_readable = true;
    uint16_t dserr_before = 0xffff, dserr_after = 0xffff;
};
struct Result {
    GuestBufferReceipt guest_buffer;
    bool complete = false;
    const char *status = "PARTIAL", *reason = "unattempted";
    uint32_t ticks_begin = 0, ticks_end = 0;
    PSN current, front, terminal;
    int16_t current_err = unattempted, front_err = unattempted;
    int16_t terminal_err = unattempted, info_err = unattempted;
    unsigned next_calls = 0, info_calls = 0;
    std::vector<Process> processes;
};
inline bool contains(const Result &r, const PSN &psn) {
    for (const auto &p : r.processes) if (p.psn == psn) return true;
    return false;
}
inline Result collect(API &api) {
    Result r;
    r.ticks_begin = api.ticks();
    // One census is a bounded sequence of queries, NOT an atomic OS snapshot.
    // A concurrent exit or failed call invalidates coverage; no partial zero is scored.
    r.current_err = api.current(r.current);
    if (r.current_err || !r.current.canonical()) r.reason = "current-unavailable";
    else {
        r.front_err = api.front(r.front);
        if (r.front_err || !r.front.canonical()) r.reason = "front-unavailable";
        else {
            PSN cursor;
            for (;;) {
                r.terminal_err = api.next(cursor);
                ++r.next_calls;
                r.terminal = cursor;
                if (r.terminal_err == proc_not_found && cursor.none()) {
                    if (contains(r, r.current) && contains(r, r.front)) {
                        r.complete = true; r.status = "COMPLETE"; r.reason = "end-of-list";
                    } else r.reason = "missing-positive-control";
                    break;
                }
                if (r.terminal_err) { r.reason = "next-error"; break; }
                if (!cursor.canonical()) { r.reason = "noncanonical-psn"; break; }
                if (contains(r, cursor)) { r.reason = "duplicate-psn"; break; }
                // Allow the 65th NEXT only to witness normal termination of 64 entries.
                if (r.processes.size() == process_limit) { r.reason = "process-limit"; break; }
                Process p;
                bool valid = false;
                r.info_err = api.info(cursor, p, valid);
                ++r.info_calls;
                if (r.info_err) { r.reason = "info-error"; break; }
                if (!valid || !(p.psn == cursor)) { r.reason = "invalid-info"; break; }
                r.processes.push_back(p);
            }
        }
    }
    r.ticks_end = api.ticks();
    return r;
}
inline std::string hex(uint32_t n) {
    char b[9]; std::snprintf(b, sizeof(b), "%08x", n); return b;
}
inline std::string psn_json(const PSN &p) {
    return "[" + std::to_string(p.high) + "," + std::to_string(p.low) + "]";
}
inline std::string byte_hex(const std::string &s) {
    std::string out;
    for (unsigned char c : s) { char b[3]; std::snprintf(b, sizeof(b), "%02x", c); out += b; }
    return out;
}
inline std::string quoted(const std::string &s) { return "\"" + json_escape(s) + "\""; }
inline std::string error_json(int16_t e) { return e == unattempted ? "null" : std::to_string(e); }
inline std::string process_json(const Process &p) {
    return "{\"psn\":" + psn_json(p.psn) + ",\"name\":" + quoted(macroman_to_utf8(p.name))
            + ",\"nameHex\":" + quoted(byte_hex(p.name)) + ",\"typeHex\":" + quoted(hex(p.type))
            + ",\"signatureHex\":" + quoted(hex(p.signature)) + ",\"launchDate\":" + std::to_string(p.launch_date)
            + ",\"appSpec\":{\"vRefNum\":" + std::to_string(p.volume) + ",\"parID\":" + std::to_string(p.parent_id)
            + ",\"name\":" + quoted(macroman_to_utf8(p.file_name)) + ",\"nameHex\":" + quoted(byte_hex(p.file_name)) + "}}";
}
inline std::string guest_buffer_json(const GuestBufferReceipt &g) {
    std::string j = "{\"mode\":\"guest-owned-full\",\"ptrHex\":" + quoted(hex(g.ptr))
            + ",\"size\":" + std::to_string(g.size)
            + ",\"allocationReturned\":" + (g.allocation_returned ? "true" : "false")
            + ",\"allocationErr\":" + error_json(g.alloc_err)
            + ",\"spanValid\":" + (g.span_ok ? "true" : "false")
            + ",\"queryCalls\":" + std::to_string(g.query_calls)
            + ",\"exportChunks\":" + std::to_string(g.export_chunks)
            + ",\"guardsValid\":" + (g.guards_valid ? "true" : "false")
            + ",\"disposalAttempted\":" + (g.disposal_attempted ? "true" : "false")
            + ",\"disposalReturned\":" + (g.disposal_returned ? "true" : "false")
            + ",\"disposalErr\":" + error_json(g.dispose_err)
            + ",\"dserrBefore\":" + (g.dserr_before_readable ? std::to_string(g.dserr_before) : "null")
            + ",\"dserrAfter\":" + (g.dserr_after_readable ? std::to_string(g.dserr_after) : "null") + "}";
    return j;
}
inline std::string serialize(const Result &r, const std::string &nonce, uint64_t sequence) {
    std::string j = "{\"schemaVersion\":1,\"source\":\"ProcessManager\",\"nonce\":" + quoted(nonce)
        + ",\"sequence\":" + std::to_string(sequence) + ",\"status\":" + quoted(r.status)
        + ",\"complete\":" + (r.complete ? "true" : "false") + ",\"reason\":" + quoted(r.reason)
        + ",\"ticksBegin\":" + std::to_string(r.ticks_begin) + ",\"ticksEnd\":" + std::to_string(r.ticks_end)
        + ",\"limit\":" + std::to_string(process_limit)
        + ",\"current\":{\"err\":" + error_json(r.current_err) + ",\"psn\":" + psn_json(r.current) + "}"
        + ",\"front\":{\"err\":" + error_json(r.front_err) + ",\"psn\":" + psn_json(r.front) + "}"
        + ",\"enumeration\":{\"nextCalls\":" + std::to_string(r.next_calls)
        + ",\"infoCalls\":" + std::to_string(r.info_calls) + ",\"lastInfoErr\":" + error_json(r.info_err)
        + ",\"terminalErr\":" + error_json(r.terminal_err) + ",\"terminalPSN\":" + psn_json(r.terminal)
        + "},\"processes\":[";
    bool first = true;
    for (const auto &p : r.processes) {
        if (!first) j += ',';
        first = false;
        j += process_json(p);
    }
    j += "]";
    if (r.guest_buffer.selected) j += ",\"guestBuffer\":" + guest_buffer_json(r.guest_buffer);
    return j + "}";
}

// Classic Universal Interfaces Processes.h (Apple, QuickTime 6.0.2):
// https://www.cs.vu.nl/~eliens/research/media/lib-of-vs-libs-QTDevWin-CIncludes-Processes.h.html
// Pascal OSErr result slot, arguments in declaration order, selector on stack.
// GetFrontProcess's inline has an additional -1 LONG before selector $0039.
// These are query thunks only. Neither SetFrontProcess nor termination is admitted.
inline std::vector<uint8_t> thunk(uint16_t selector) {
    if (selector < 0x37 || selector > 0x3a) return {};
    std::vector<uint8_t> b = {0x3f,0x3c,0x80,0x00, // result sentinel; move.w #-32768,-(sp)
                            0x2f,0x08};          // move.l a0,-(sp) = PSN pointer
    if (selector == 0x3a) { b.push_back(0x2f); b.push_back(0x09); } // info pointer
    if (selector == 0x39) {
        const uint8_t front_arg[] = {0x70,0xff,0x2f,0x00};
        b.insert(b.end(), front_arg, front_arg + sizeof(front_arg));
    }
    const uint8_t tail[] = {0x3f,0x3c,0x00,static_cast<uint8_t>(selector),0xa8,0x8f,
                            0x30,0x1f,0x4e,0x75}; // pop OSErr, RTS
    b.insert(b.end(), tail, tail + sizeof(tail));
    return b;
}

// W26 current-only trial: caller supplies a real NewPtrSysClear(24) allocation.
// Assemble/disassemble: m68k-elf-as -m68020; m68k-elf-objdump -d. A2 is saved
// below the caller's SP and preserved across the Pascal API. Exactly six longs
// are initialized/read: PSN plus four guards. Guest loads return the bytes in
// D1..D6, avoiding host interpretation of a guest VM pointer after the call.
inline std::vector<uint8_t> guest_psn_thunk() {
    return {
        0x2f,0x0a, 0x24,0x48, 0x72,0x05, // save A2; A2=A0; D1=5
        0x20,0xfc,0xa5,0xa5,0xa5,0xa5,   // fill: move.l #A5,(A0)+
        0x51,0xc9,0xff,0xf8, 0x20,0x4a, // dbra D1,fill; A0=A2
        0x3f,0x3c,0x80,0x00, 0x2f,0x08, // Pascal result and PSN pointer
        0x3f,0x3c,0x00,0x37, 0xa8,0x8f, 0x30,0x1f,
        0x22,0x1a, 0x24,0x1a, 0x26,0x1a, // PSN -> D1/D2; guards -> D3..D6
        0x28,0x1a, 0x2a,0x1a, 0x2c,0x1a,
        0x24,0x5f, 0x4e,0x75             // restore A2; RTS
    };
}

// Memory Manager errors are MemErr, not an assumed D0 result. Sample the
// guest low-memory word immediately after the real trap, in the guest lane.
// Apple Inside Macintosh: https://dev.os9.ca/techpubs/mac/Memory/Memory-14.html
inline std::vector<uint8_t> guest_memory_thunk(bool allocate) {
    return {static_cast<uint8_t>(allocate ? 0xa7 : 0xa0),
            static_cast<uint8_t>(allocate ? 0x1e : 0x1f),
            0x32,0x38,0x02,0x20, 0x4e,0x75}; // move.w MemErr,D1; RTS
}
} // namespace ns_process_census
#endif
