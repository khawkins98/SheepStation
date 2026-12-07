// Default-off full census with request-owned guest Memory Manager storage.
// Included by the adapter only; no RPC thread or interrupt may execute it.
#ifndef NS_PROCESS_CENSUS_GUEST_FULL_H
#define NS_PROCESS_CENSUS_GUEST_FULL_H
#include <array>
#include "hle_guest_span.h"
#include "vm_guest_buffer.h"

namespace ns_process_census {
struct GuestFullLayout {
    enum : uint32_t { size = 240, psn = 16, info = 32, name = 96, spec = 144,
                      chunk = 24, chunks = size / chunk, query_limit = 131 };
    static bool guard(unsigned i) {
        return i < psn || (i >= psn + 8 && i < info) ||
               (i >= info + 60 && i < name) || (i >= name + 32 && i < spec) ||
               i >= spec + 70;
    }
};

// Independent assembly pins live in test_process_census.py. A2 retains the
// allocation across MixedMode; the query saves/restores the caller's A2. All
// API output pointers are within the owned 240 bytes, never the code aperture.
inline std::vector<uint8_t> guest_full_query_thunk(uint16_t selector) {
    if (selector < 0x37 || selector > 0x3a) return {};
    std::vector<uint8_t> b = {
        0x2f,0x0a, 0x24,0x48, 0x72,0x3b, // save A2; A2=A0; 60 longs
        0x20,0xfc,0xa5,0xa5,0xa5,0xa5,
        0x51,0xc9,0xff,0xf8, 0x41,0xea,0x00,0x10 // fill; A0=PSN
    };
    auto add = [&](std::initializer_list<uint8_t> bytes) { b.insert(b.end(), bytes); };
    if (selector == 0x38 || selector == 0x3a)
        add({0x20,0x82, 0x21,0x43,0x00,0x04}); // input D2/D3 -> PSN
    if (selector == 0x3a) {
        add({0x43,0xea,0x00,0x20, 0x22,0xbc,0x00,0x00,0x00,0x3c,
             0x41,0xea,0x00,0x60, 0x23,0x48,0x00,0x04,
             0x41,0xea,0x00,0x90, 0x23,0x48,0x00,0x38,
             0x41,0xea,0x00,0x10}); // info length/name/spec, then restore PSN A0
    }
    auto query = thunk(selector);
    b.insert(b.end(), query.begin(), query.end() - 2); // replace only the RTS
    add({0x24,0x5f, 0x4e,0x75}); // restore A2; RTS
    return b;
}
inline std::vector<uint8_t> guest_full_export_thunk() {
    return {0x22,0x18, 0x24,0x18, 0x26,0x18, 0x28,0x18,
            0x2a,0x18, 0x2c,0x18, 0x4e,0x75}; // six guest longs -> D1..D6
}
inline bool guest_full_enabled() {
    const char *v = std::getenv("NS_UI_PROCESS_CENSUS_GUEST_FULL");
    return v && std::strcmp(v, "1") == 0;
}

class GuestFullAPI : public API {
    using L = GuestFullLayout;
    static constexpr uint32_t poison = 0xa5a5a5a5u;
    std::array<uint8_t, L::size> bytes{};
    GuestBufferReceipt receipt;
    const char *failure = nullptr;
    bool owned = false, failed = false;
    bool entry_diagnostic = false;

    static uint32_t query_entry(uint16_t selector) {
        // Lazy construction only in the full opt-in mode; immutable addresses
        // prevent stale translated code after one selector replaces another.
        static const std::array<uint32_t, 4> entries = [] {
            std::array<uint32_t, 4> out{};
            for (unsigned i = 0; i < out.size(); ++i) {
                auto b = guest_full_query_thunk(0x37 + i);
                out[i] = uint32(SheepProc(b.data(), b.size()));
            }
            return out;
        }();
        return entries[selector - 0x37];
    }
    int16_t refuse(const char *why) {
        if (!failed) failure = why;
        failed = true;
        return unattempted;
    }
    static bool read_dserr(uint16_t &out) {
        // #3609: read 16-bit big-endian DSErrCode ($0AF0) via the VM-aware HLE
        // access contract instead of flat ReadMacInt16(), so VM-on remapped or
        // unreadable low-memory reads fail closed with explicit evidence.
        const uint8_t *raw = ns_hle_guest_span_access(
            NS_HLE_SITE_E2E_OBSERVER, 0x0af0u, 2u, VMGB_ACCESS_READ);
        if (!raw) return false;
        out = static_cast<uint16_t>((uint16_t(raw[0]) << 8) | raw[1]);
        return true;
    }
    static void format_dserr(bool readable, uint16_t value, char *buf, size_t n) {
        if (!readable) std::snprintf(buf, n, "unreadable");
        else std::snprintf(buf, n, "%04x", value);
    }
    uint32_t word(unsigned off) const {
        return (uint32_t(bytes[off]) << 24) | (uint32_t(bytes[off + 1]) << 16) |
               (uint32_t(bytes[off + 2]) << 8) | bytes[off + 3];
    }
    PSN psn(unsigned off) const {
        PSN p; p.high = word(off); p.low = word(off + 4); return p;
    }
    bool export_bytes() {
        static const uint32 entry = [] {
            auto b = guest_full_export_thunk(); return uint32(SheepProc(b.data(), b.size()));
        }();
        bytes.fill(0);
        for (unsigned off = 0; off < L::size; off += L::chunk) {
            // The whole allocation was validated once and stays owned until
            // disposal. Recheck each range before adding offsets; never accept
            // an API-returned pointer as authority to read another object.
            if (!owned || off > L::size - L::chunk ||
                uint64_t(receipt.ptr) + off + L::chunk > UINT64_C(0x100000000)) return false;
            M68kRegisters r = {};
            r.a[0] = receipt.ptr + off;
            for (unsigned i = 1; i <= 6; ++i) r.d[i] = 0xdeadbeefu;
            Execute68k(entry, &r);
            ++receipt.export_chunks;
            if (uint64_t(r.a[0]) != uint64_t(receipt.ptr) + off + L::chunk || r.a[2]) return false;
            for (unsigned i = 0; i < 6; ++i) {
                const uint32_t v = r.d[i + 1];
                // Conservative refusal if a returned register retains its host
                // sentinel; never turn a partial register export into a record.
                if (v == 0xdeadbeefu) return false;
                for (unsigned j = 0; j < 4; ++j) bytes[off + i * 4 + j] = v >> (24 - 8 * j);
            }
        }
        return true;
    }
    int16_t query(uint16_t selector, const PSN &input) {
        if (!owned || failed || receipt.query_calls == L::query_limit)
            return refuse("guest-full-query-refused");
        M68kRegisters r = {};
        r.a[0] = receipt.ptr; r.d[2] = input.high; r.d[3] = input.low;
        const uint32 entry = query_entry(selector);
        // Each Process Manager query owns a fresh observer window. A refused
        // begin is not a guest return; finish() still owns this allocation.
        if (entry_diagnostic && !ns_process_census_diag_begin(1, entry,
                guest_full_query_thunk(selector).size(), receipt.ptr, L::size, selector)) {
            fprintf(stderr, "[PROCESS-CENSUS-GUEST-FULL] QUERY_REFUSED selector=%04x ptr=%08x reason=entry-observer-refusal guest_return=unmeasured\n",
                    selector, receipt.ptr);
            return refuse("guest-full-entry-refused");
        }
        ++receipt.query_calls;
        fprintf(stderr, "[PROCESS-CENSUS-GUEST-FULL] CALL n=%u selector=%04x entry=%08x ptr=%08x size=%u\n",
                receipt.query_calls, selector, entry, receipt.ptr, L::size);
        fflush(stderr);
        Execute68k(entry, &r);
        const int16_t err = static_cast<int16_t>(r.d[0] & 0xffff);
        const bool authenticated = !entry_diagnostic || ns_process_census_diag_end();
        fprintf(stderr, "[PROCESS-CENSUS-GUEST-FULL] RETURN n=%u selector=%04x err=%d a2=%08x observer_requested=%u observer_authenticated=%u\n",
                receipt.query_calls, selector, err, r.a[2], entry_diagnostic,
                entry_diagnostic && authenticated);
        if (!authenticated) return refuse("guest-full-query-unauthenticated");
        if (r.a[2]) return refuse("guest-full-register-mismatch");
        const unsigned before = receipt.export_chunks;
        fprintf(stderr, "[PROCESS-CENSUS-GUEST-FULL] EXPORT_CALL n=%u chunks=%u bytes=%u\n",
                receipt.query_calls, L::chunks, L::size);
        fflush(stderr);
        const bool exported = export_bytes();
        bool guards = exported;
        int bad_guard = -1;
        if (guards)
            for (unsigned i = 0; i < bytes.size(); ++i)
                if (L::guard(i) && bytes[i] != 0xa5) {
                    guards = false; if (bad_guard < 0) bad_guard = i;
                }
        receipt.guards_valid = guards;
        fprintf(stderr, "[PROCESS-CENSUS-GUEST-FULL] EXPORT_RETURN n=%u chunks=%u exported=%u guards=%u bad_guard=%d observed=%02x\n",
                receipt.query_calls, receipt.export_chunks - before, exported, guards,
                bad_guard, bad_guard < 0 ? 0xa5 : bytes[bad_guard]);
        if (!exported) return refuse("guest-full-export-refused");
        if (!guards) return refuse("guest-full-guard-mismatch");
        return err;
    }
    int16_t psn_query(uint16_t selector, PSN &p) {
        const int16_t err = query(selector, p);
        if (failed) return unattempted;
        p = psn(L::psn);
        // NEXT's authentic -600/nil is checked by collect(). Error returns do
        // not license use of their output, but remain real API error receipts.
        if (!err && (p.high == poison || p.low == poison))
            return refuse("guest-full-psn-unwritten");
        return err;
    }
public:
    explicit GuestFullAPI(bool diagnostic = false) : entry_diagnostic(diagnostic) {}
    bool allocate() {
        receipt.selected = true; receipt.size = L::size;
        receipt.dserr_before_readable = read_dserr(receipt.dserr_before);
        if (!receipt.dserr_before_readable) {
            receipt.dserr_before = 0xffffu;
            fprintf(stderr, "[PROCESS-CENSUS-GUEST-FULL] ALLOC_REFUSED size=%u reason=guest-full-dserr-unreadable-before\n",
                    L::size);
            refuse("guest-full-dserr-unreadable-before");
            return false;
        }
        // 0xFFFF is Mac OS ROM SysError initialization (not a real bomb/error; v02.28 holds 0xFFFF at READY).
        if (receipt.dserr_before && receipt.dserr_before != 0xffffu) { refuse("guest-full-error-before"); return false; }
        static const uint32 entry = [] {
            auto b = guest_memory_thunk(true); return uint32(SheepProc(b.data(), b.size()));
        }();
        M68kRegisters r = {}; r.d[0] = L::size; r.d[1] = 0x8000;
        fprintf(stderr, "[PROCESS-CENSUS-GUEST-FULL] ALLOC_CALL size=%u entry=%08x af0=%04x\n",
                L::size, entry, receipt.dserr_before);
        fflush(stderr);
        Execute68k(entry, &r);
        receipt.allocation_returned = true; receipt.ptr = r.a[0];
        receipt.alloc_err = static_cast<int16_t>(r.d[1] & 0xffff);
        receipt.span_ok = receipt.ptr && !(receipt.ptr & 3u) &&
                         uint64_t(receipt.ptr) + L::size <= UINT64_C(0x100000000);
        fprintf(stderr, "[PROCESS-CENSUS-GUEST-FULL] ALLOC_RETURN ptr=%08x size=%u memerr=%d raw_d0=%08x span_ok=%u\n",
                receipt.ptr, L::size, receipt.alloc_err, r.d[0], receipt.span_ok);
        if (receipt.alloc_err || !receipt.span_ok) { refuse("guest-full-allocation-refused"); return false; }
        owned = true; return true;
    }
    void finish(Result &result) {
        if (owned) {
            static const uint32 entry = [] {
                auto b = guest_memory_thunk(false); return uint32(SheepProc(b.data(), b.size()));
            }();
            M68kRegisters r = {}; r.a[0] = receipt.ptr; r.d[1] = 0x8000;
            receipt.disposal_attempted = true;
            fprintf(stderr, "[PROCESS-CENSUS-GUEST-FULL] DISPOSE_CALL ptr=%08x entry=%08x\n", receipt.ptr, entry);
            fflush(stderr);
            Execute68k(entry, &r);
            receipt.disposal_returned = true; owned = false;
            receipt.dispose_err = static_cast<int16_t>(r.d[1] & 0xffff);
            fprintf(stderr, "[PROCESS-CENSUS-GUEST-FULL] DISPOSE_RETURN ptr=%08x memerr=%d raw_d0=%08x\n",
                    receipt.ptr, receipt.dispose_err, r.d[0]);
            if (receipt.dispose_err) refuse("guest-full-disposal-refused");
        }
        receipt.dserr_after_readable = read_dserr(receipt.dserr_after);
        if (!receipt.dserr_after_readable) {
            receipt.dserr_after = 0xffffu;
            refuse("guest-full-dserr-unreadable-after");
        } else if (receipt.dserr_after && receipt.dserr_after != 0xffffu) {
            refuse("guest-full-error-after");
        }
        if (failure) { result.complete = false; result.status = "PARTIAL"; result.reason = failure; }
        result.guest_buffer = receipt;
        char af0_before_buf[16], af0_after_buf[16];
        format_dserr(receipt.dserr_before_readable, receipt.dserr_before, af0_before_buf, sizeof(af0_before_buf));
        format_dserr(receipt.dserr_after_readable, receipt.dserr_after, af0_after_buf, sizeof(af0_after_buf));
        fprintf(stderr, "[PROCESS-CENSUS-GUEST-FULL] SEALED ptr=%08x queries=%u chunks=%u guards=%u disposed=%u memerr=%d af0_before=%s af0_after=%s complete=%u reason=%s\n",
                receipt.ptr, receipt.query_calls, receipt.export_chunks, receipt.guards_valid,
                receipt.disposal_returned, receipt.dispose_err, af0_before_buf,
                af0_after_buf, result.complete, result.reason);
    }
    uint32_t ticks() override { return ReadMacInt32(0x016a); }
    int16_t current(PSN &p) override { return psn_query(0x37, p); }
    int16_t front(PSN &p) override { return psn_query(0x39, p); }
    int16_t next(PSN &p) override { return psn_query(0x38, p); }
    int16_t info(const PSN &p, Process &out, bool &valid) override {
        valid = false;
        const int16_t err = query(0x3a, p);
        if (err || failed) return err;
        const unsigned name_len = bytes[L::name], file_len = bytes[L::spec + 6];
        // Faceless/background processes on 9.2.2 can legitimately have an empty name or
        // empty FSSpec.name (len == 0); poison (0xa5) still fails the > 31 / > 63 bounds.
        if (word(L::info) != 60 || word(L::info + 4) != receipt.ptr + L::name ||
            word(L::info + 56) != receipt.ptr + L::spec || !(psn(L::psn) == p) ||
            !(psn(L::info + 8) == p) || name_len > 31 || file_len > 63 ||
            !word(L::info + 16) || !word(L::info + 20) ||
            word(L::info + 16) == poison || word(L::info + 20) == poison ||
            (bytes[L::spec] == 0xa5 && bytes[L::spec + 1] == 0xa5) ||
            word(L::info + 48) == poison || word(L::spec + 2) == poison)
            return refuse("guest-full-invalid-info");
        out.psn = psn(L::info + 8); out.type = word(L::info + 16);
        out.signature = word(L::info + 20); out.launch_date = word(L::info + 48);
        out.volume = static_cast<int16_t>((uint16_t(bytes[L::spec]) << 8) | bytes[L::spec + 1]);
        out.parent_id = word(L::spec + 2);
        out.name.assign(reinterpret_cast<const char *>(bytes.data() + L::name + 1), name_len);
        out.file_name.assign(reinterpret_cast<const char *>(bytes.data() + L::spec + 7), file_len);
        valid = true; return err;
    }
};

inline Result collect_guest_full(bool entry_diagnostic = false) {
    GuestFullAPI api(entry_diagnostic);
    Result result;
    result.ticks_begin = api.ticks();
    if (api.allocate()) result = collect(api);
    // All normal returned paths with confirmed ownership release exactly once.
    // No destructor or host worker attempts a trap during unwinding/nonreturn.
    api.finish(result);
    result.ticks_end = api.ticks();
    return result;
}
} // namespace ns_process_census
#endif
