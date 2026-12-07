// Guest adapter for the default-off Process Manager census. Included only by
// emul_op.cpp: no host RPC/thread can invoke these nested guest calls.
#ifndef NS_PROCESS_CENSUS_GUEST_H
#define NS_PROCESS_CENSUS_GUEST_H
#include "process_census.h"
#include "cpu_emulation.h"
#include "thunks.h"
#include "xlowmem.h"
#include "process_census_entry_diag.h"
#include <cstring>
#include <cstdlib>
#include "process_census_guest_full.h"
#include "ui_foreground.h"
#include "ui_dialog_text_guest.h"

namespace ns_process_census {
inline ns_ui_foreground::Capture guest_foreground_snapshot(
        const ns_ui_foreground::Serializer &serialize) {
    GuestFullAPI api;
    ns_ui_foreground::Capture capture;
    if (api.allocate()) capture = ns_ui_foreground::capture(api, serialize);
    Result cleanup;
    cleanup.complete = true; // Returned buffer operations, not census completeness.
    api.finish(cleanup);
    capture.buffer = cleanup.guest_buffer;
    capture.ticks_end = api.ticks();
    if (!cleanup.complete) {
        capture.state = ns_ui_foreground::State::unavailable;
        capture.reason = cleanup.reason;
        capture.snapshot.clear();
    }
    return capture;
}

class GuestAPI : public API {
    // Classic mac68k ProcessInfoRec is 60 bytes, FSSpec is 70 bytes. All
    // pointers refer to our SheepMem scratch, never a host-native C struct.
    enum { psn_off = 0, info_off = 8, name_off = 68, spec_off = 324,
           guard_off = 394, scratch_size = 410 };
    SheepVar scratch{scratch_size};
    SheepVar code{32};
    unsigned calls = 0;
    bool entry_diagnostic = false;
    bool call_returned = false, call_authenticated = false;
    const char *guest_psn_reason = "guest-psn-unattempted";
    uint32_t at(unsigned off) const { return scratch.addr() + off; }
    void reset() { std::memset(Mac2HostAddr(scratch.addr()), 0xa5, scratch_size); }
    void put_psn(const PSN &p) {
        WriteMacInt32(at(psn_off), p.high); WriteMacInt32(at(psn_off + 4), p.low);
    }
    PSN read_psn(unsigned off) const {
        PSN p; p.high = ReadMacInt32(at(off)); p.low = ReadMacInt32(at(off + 4)); return p;
    }
    bool guard_ok() const {
        for (unsigned i = guard_off; i < scratch_size; ++i)
            if (ReadMacInt8(at(i)) != 0xa5) return false;
        return true;
    }
    int16_t call(uint16_t selector, uint32 guest_psn = 0, M68kRegisters *returned = nullptr) {
        call_returned = call_authenticated = false;
        auto bytes = guest_psn ? guest_psn_thunk() : thunk(selector);
        // Each new trial thunk has a permanent, immutable address. Rewriting
        // one executed address for allocation/query/disposal could reuse stale
        // 68k translations and confound the buffer-ownership experiment.
        uint32 entry = code.addr();
        if (guest_psn) {
            static const uint32 guest_entry = [] {
                auto b = guest_psn_thunk(); return uint32(SheepProc(b.data(), b.size()));
            }();
            entry = guest_entry;
        } else Host2Mac_memcpy(entry, bytes.data(), bytes.size());
        M68kRegisters r = {};
        r.a[0] = guest_psn ? guest_psn : at(psn_off); r.a[1] = at(info_off);
        if (entry_diagnostic && !ns_process_census_diag_begin(1, entry,
                bytes.size(), guest_psn ? guest_psn : scratch.addr(),
                guest_psn ? 24 : scratch_size, selector)) return unattempted;
        // A missing RETURN is an unfinished guest query, not an empty list.
        // The runner retains its outer timeout; a call bound cannot interrupt
        // a nested Execute68k that fails to return. One live return does not
        // establish safety for every caller or arm.
        fprintf(stderr, "[PROCESS-CENSUS] CALL n=%u selector=%04x\n", ++calls, selector);
        fflush(stderr);
        Execute68k(entry, &r);
        call_returned = true;
        if (returned) *returned = r;
        if (entry_diagnostic && !ns_process_census_diag_end()) return unattempted;
        call_authenticated = true;
        const int16_t err = static_cast<int16_t>(r.d[0] & 0xffff);
        fprintf(stderr, "[PROCESS-CENSUS] RETURN n=%u err=%d\n", calls, err);
        return err;
    }
    int16_t psn_call(uint16_t selector, PSN &p, bool input) {
        reset();
        if (input) put_psn(p);
        int16_t err = call(selector);
        p = read_psn(psn_off);
        if (!guard_ok() || (p.high == 0xa5a5a5a5 && p.low == 0xa5a5a5a5))
            return unattempted; // cannot authenticate output, even if D0 said noErr
        return err;
    }
    int16_t current_guest_psn(PSN &p) {
        constexpr uint32 size = 24, poison = 0xa5a5a5a5u;
        static const uint32 alloc_entry = [] {
            auto b = guest_memory_thunk(true); return uint32(SheepProc(b.data(), b.size()));
        }();
        static const uint32 dispose_entry = [] {
            auto b = guest_memory_thunk(false); return uint32(SheepProc(b.data(), b.size()));
        }();
        M68kRegisters allocation = {};
        allocation.d[0] = size; allocation.d[1] = 0x8000;
        guest_psn_reason = "guest-psn-allocation-pending";
        fprintf(stderr, "[PROCESS-CENSUS-GUEST-PSN] ALLOC_CALL size=%u entry=%08x\n", size, alloc_entry);
        fflush(stderr);
        Execute68k(alloc_entry, &allocation);
        const uint32 ptr = allocation.a[0];
        const int16_t alloc_err = static_cast<int16_t>(allocation.d[1] & 0xffff);
        const bool span_ok = ptr && !(ptr & 3u) && uint64_t(ptr) + size <= UINT64_C(0x100000000);
        fprintf(stderr, "[PROCESS-CENSUS-GUEST-PSN] ALLOC_RETURN ptr=%08x size=%u memerr=%d raw_d0=%08x span_ok=%u\n",
                ptr, size, alloc_err, allocation.d[0], span_ok);
        if (alloc_err || !span_ok) {
            // A contradictory/error return does not establish ownership. Never
            // dispose a possibly stale pointer merely to claim balanced cleanup.
            guest_psn_reason = "guest-psn-allocation-refused";
            fprintf(stderr, "[PROCESS-CENSUS-GUEST-PSN] REFUSED stage=allocation disposal=not-attempted ownership=unconfirmed\n");
            return unattempted;
        }
        M68kRegisters result = {};
        guest_psn_reason = "guest-psn-query-pending";
        const int16_t err = call(0x37, ptr, &result);
        const bool guard = call_returned && result.d[3] == poison && result.d[4] == poison &&
                           result.d[5] == poison && result.d[6] == poison && result.a[2] == 0;
        const bool output_written = result.d[1] != poison && result.d[2] != poison;
        if (call_returned)
            fprintf(stderr, "[PROCESS-CENSUS-GUEST-PSN] QUERY_RETURN ptr=%08x err=%d psn=%08x:%08x guard=%08x:%08x:%08x:%08x guard_valid=%u output_written=%u a2=%08x observer_authenticated=%u\n",
                    ptr, static_cast<int16_t>(result.d[0] & 0xffff), result.d[1], result.d[2],
                    result.d[3], result.d[4], result.d[5], result.d[6],
                    guard, output_written, result.a[2], call_authenticated);
        else
            fprintf(stderr, "[PROCESS-CENSUS-GUEST-PSN] QUERY_REFUSED ptr=%08x reason=entry-observer-refusal guest_return=unmeasured\n", ptr);
        // A refused or returned query, including an API error or corrupt guard,
        // releases precisely the confirmed allocation. Nonreturn is bounded only
        // by the runner; no host thread can safely dispose an in-use guest Ptr.
        M68kRegisters disposal = {};
        disposal.a[0] = ptr; disposal.d[1] = 0x8000;
        guest_psn_reason = "guest-psn-disposal-pending";
        fprintf(stderr, "[PROCESS-CENSUS-GUEST-PSN] DISPOSE_CALL ptr=%08x entry=%08x\n", ptr, dispose_entry);
        fflush(stderr);
        Execute68k(dispose_entry, &disposal);
        const int16_t dispose_err = static_cast<int16_t>(disposal.d[1] & 0xffff);
        fprintf(stderr, "[PROCESS-CENSUS-GUEST-PSN] DISPOSE_RETURN ptr=%08x memerr=%d raw_d0=%08x\n",
                ptr, dispose_err, disposal.d[0]);
        if (dispose_err) guest_psn_reason = "guest-psn-disposal-refused";
        // The observer can refuse BEFORE Execute68k. Its untouched host result
        // struct is not a guest guard/output observation. An actual host return
        // with incomplete FE41 ownership is likewise not an authenticated call.
        else if (!call_returned) guest_psn_reason = "guest-psn-query-refused";
        else if (!call_authenticated) guest_psn_reason = "guest-psn-query-unauthenticated";
        else if (!guard) guest_psn_reason = "guest-psn-guard-mismatch";
        else if (err) { guest_psn_reason = "guest-psn-api-error"; return err; }
        else if (!output_written) guest_psn_reason = "guest-psn-query-unavailable";
        else {
            p.high = result.d[1]; p.low = result.d[2];
            guest_psn_reason = p.canonical() ? "guest-psn-current-only" : "guest-psn-noncanonical";
            return err;
        }
        return unattempted;
    }
public:
    // Only the diagnostic request uses this prelude. Its RTS executes from a
    // separate permanent cell: rewriting the same address before the query
    // would confound reentry with stale 68k translations. The admitted W26
    // query uses a separate immutable 48-byte thunk; bare modes never get here.
    // A returning RTS does not prove the allocator or A88F safe.
    bool entry_control() {
        entry_diagnostic = true;
        static const uint8_t rts[] = {0x4e, 0x75};
        static const uint32_t entry = SheepProc(rts, sizeof(rts));
        M68kRegisters r = {};
        if (!ns_process_census_diag_begin(0, entry, sizeof(rts),
                scratch.addr(), scratch_size, 0)) return false;
        Execute68k(entry, &r);
        return ns_process_census_diag_end();
    }
    static bool current_only() {
        const char *v = std::getenv("NS_UI_PROCESS_CENSUS_GUEST_PSN");
        return v && std::strcmp(v, "1") == 0;
    }
    const char *current_only_reason() const { return guest_psn_reason; }
    uint32_t ticks() override { return ReadMacInt32(0x016a); }
    int16_t current(PSN &p) override { return current_only() ? current_guest_psn(p) : psn_call(0x37, p, false); }
    int16_t front(PSN &p) override { return current_only() ? unattempted : psn_call(0x39, p, false); }
    int16_t next(PSN &p) override { return current_only() ? unattempted : psn_call(0x38, p, true); }
    int16_t info(const PSN &p, Process &out, bool &valid) override {
        if (current_only()) { valid = false; return unattempted; }
        reset(); put_psn(p); valid = false;
        WriteMacInt32(at(info_off), 60);
        WriteMacInt32(at(info_off + 4), at(name_off));
        WriteMacInt32(at(info_off + 56), at(spec_off));
        int16_t err = call(0x3a);
        if (err) return err;
        const unsigned name_len = ReadMacInt8(at(name_off));
        const unsigned file_len = ReadMacInt8(at(spec_off + 6));
        if (!guard_ok() || ReadMacInt32(at(info_off)) != 60 ||
            ReadMacInt32(at(info_off + 4)) != at(name_off) ||
            ReadMacInt32(at(info_off + 56)) != at(spec_off) ||
            name_len == 0 || name_len > 31 || file_len == 0 || file_len > 63)
            return err;
        out.psn = read_psn(info_off + 8);
        out.type = ReadMacInt32(at(info_off + 16));
        out.signature = ReadMacInt32(at(info_off + 20));
        out.launch_date = ReadMacInt32(at(info_off + 48));
        out.volume = static_cast<int16_t>(ReadMacInt16(at(spec_off)));
        out.parent_id = ReadMacInt32(at(spec_off + 2));
        out.name.assign(reinterpret_cast<const char *>(Mac2HostAddr(at(name_off + 1))), name_len);
        out.file_name.assign(reinterpret_cast<const char *>(Mac2HostAddr(at(spec_off + 7))), file_len);
        valid = out.psn == p;
        return err;
    }
};

// Caller is the existing SynchIdleTime EMUL_OP service, never an interrupt
// probe. These query traps may page/schedule; offline ABI tests do not prove
// they return safely on every arm. W26/W29 qualified the guest-owned modes
// once each on ROM 9.0.1/NK v02.27 x VM on x private Photoshop 9.2.2 clones.
inline std::string guest_census(const std::string &nonce) {
    static bool active = false;
    static uint64_t sequence = 0;
    const uint64_t request_sequence = ++sequence;
    Result r;
    const char *gate = std::getenv("NS_UI_PROCESS_CENSUS");
    if (!gate || std::strcmp(gate, "1") != 0) { r.status = "UNAVAILABLE"; r.reason = "disabled"; }
    else if (active) { r.status = "UNAVAILABLE"; r.reason = "reentrant"; }
    // SheepMem output pointers are not guest-owned VM buffers. Require one
    // explicit guest-owned mode before constructing an adapter or entering guest code;
    // the base gate alone must never fall through to the legacy scratch path.
    else if (guest_full_enabled() && GuestAPI::current_only()) {
        r.status = "UNAVAILABLE"; r.reason = "conflicting-guest-modes";
    } else if (!guest_full_enabled() && !GuestAPI::current_only()) {
        r.status = "UNAVAILABLE"; r.reason = "guest-mode-required";
    } else if (ReadMacInt32(XLM_RUN_MODE) != MODE_EMUL_OP) {
        r.status = "UNAVAILABLE"; r.reason = "not-emul-op";
    } else {
        active = true;
        struct Reset { bool &v; ~Reset() { v = false; } } reset{active};
        fprintf(stderr, "[PROCESS-CENSUS] BEGIN nonce=%s sequence=%llu\n", nonce.c_str(),
                static_cast<unsigned long long>(request_sequence));
        fflush(stderr);
        GuestAPI api;
        const char *diag = std::getenv("NS_UI_PROCESS_CENSUS_ENTRY_DIAG");
        const bool entry_diagnostic = diag && std::strcmp(diag, "1") == 0;
        if (guest_full_enabled()) {
            if (!entry_diagnostic || api.entry_control()) r = collect_guest_full(entry_diagnostic);
            else r.reason = "entry-diagnostic-rts-unavailable";
        } else if (entry_diagnostic) {
            r.ticks_begin = api.ticks();
            if (api.entry_control()) {
                r.current_err = api.current(r.current);
                r.reason = api.current_only_reason();
            } else r.reason = "entry-diagnostic-rts-unavailable";
            r.ticks_end = api.ticks();
        } else {
            // Admission above guarantees the guest-owned current-only mode.
            // Never widen this path to the legacy SheepMem enumeration.
            r.ticks_begin = api.ticks();
            r.current_err = api.current(r.current);
            r.reason = api.current_only_reason();
            r.ticks_end = api.ticks();
        }
        fprintf(stderr, "[PROCESS-CENSUS] END nonce=%s sequence=%llu status=%s reason=%s entries=%zu\n",
                nonce.c_str(), static_cast<unsigned long long>(request_sequence), r.status, r.reason,
                r.processes.size());
    }
    return serialize(r, nonce, request_sequence);
}
} // namespace ns_process_census
#endif
