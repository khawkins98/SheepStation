#ifndef NS_POST_SWEEP_CALLER_H
#define NS_POST_SWEEP_CALLER_H

#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace ns_post_sweep_caller {

enum { EXTENT = 0x7c20, RETURN_R24 = 0x4c58, DISPATCH_R24 = 0x4baa };
enum Phase { WAIT_BASE, WAIT_RETURN, WAIT_OUTSIDE, WAIT_BRIDGE, WAIT_REENTRY, DONE };
typedef int (*Read32)(uint32_t, uint32_t *);
typedef int (*Read8)(uint32_t, uint8_t *);

struct Arch {
    uint32_t d[8], a[8];
    uint16_t sr;
};

struct Capture {
    bool valid;
    uint32_t pc, base, extent;
    Arch arch;
    uint8_t code[80], stack[160];
    uint64_t code_valid[2], stack_valid[3];
};

class Recorder {
public:
    Recorder() { reset(); }
    void reset() { memset(this, 0, sizeof *this); phase_ = WAIT_BASE; }
    bool derive(Read32 rd) {
        uint32_t a = 0, b = 0;
        ++derive_tries_;
        if (!rd || !rd(0x1804, &a) || !rd(0x0570, &b) ||
            a < 0x6a6e || b < 0x4ba8) return false;
        const uint32_t ba = a - 0x6a6e, bb = b - 0x4ba8;
        if (!ba || ba != bb || (uint64_t)ba + EXTENT > 0x100000000ULL) {
            ++derive_reject_; return false;
        }
        base_ = ba; phase_ = WAIT_RETURN; return true;
    }
    Phase phase() const { return phase_; }
    uint32_t base() const { return base_; }
    const Capture &outside() const { return outside_; }
    const Capture &bridge() const { return bridge_; }
    const Capture &reentry() const { return reentry_; }

    void observe(uint32_t r24, const Arch &a, Read8 rd) {
        ++observations_;
        if (phase_ == WAIT_BASE || phase_ == DONE) return;
        if (phase_ == WAIT_RETURN) {
            if (r24 == base_ + RETURN_R24) { ++return_hits_; phase_ = WAIT_OUTSIDE; }
            return;
        }
        /* Membership is about the executed leader, while the seam presents
         * r24=PC+2.  In particular r24==base+extent still names the final
         * two-byte payload instruction.  Reject malformed tokens before the
         * subtraction so they cannot publish a wrapped PC snapshot. */
        if (r24 < 2) return;
        const uint32_t executed_pc = r24 - 2;
        const bool inside = executed_pc >= base_ && executed_pc < base_ + EXTENT;
        if (phase_ == WAIT_OUTSIDE) {
            if (inside) return;
            take(outside_, r24, a, rd, base_); phase_ = WAIT_BRIDGE; return;
        }
        if (phase_ == WAIT_BRIDGE) {
            if (inside) return;
            if (!bridge_candidate(r24, outside_.arch.a[7])) return;
            take(bridge_, r24, a, rd, base_); phase_ = WAIT_REENTRY; return;
        }
        if (phase_ == WAIT_REENTRY && r24 == base_ + DISPATCH_R24) {
            take(reentry_, r24, a, rd, base_); phase_ = DONE;
        }
    }

    void report(FILE *f) const {
        fprintf(f, "[POST-SWEEP-CALLER] base=%08x extent=%x phase=%u observations=%llu return=%llu derive=%llu reject=%llu\n",
                base_, EXTENT, (unsigned)phase_, (unsigned long long)observations_,
                (unsigned long long)return_hits_, (unsigned long long)derive_tries_,
                (unsigned long long)derive_reject_);
        if (!return_hits_) fprintf(f, "[POST-SWEEP-CALLER] NON-MEASUREMENT: authenticated return anchor not observed\n");
        dump(f, "outside", outside_); dump(f, "bridge", bridge_); dump(f, "reentry", reentry_);
    }
private:
    static bool bridge_candidate(uint32_t r24, uint32_t owner_a7) {
        if (r24 < 2 || owner_a7 < 0x10000u) return false;
        const uint32_t pc = r24 - 2;
        /* “Stack bridge” is only a run-local geometric classification: the
         * executed leader must share the external return's live-A7 64-KiB
         * segment.  The completed stream measured A7=07e1156e -> PC=07e13530
         * (+0x1fc2); no semantic identity is assigned to that address class. */
        return (pc & 0xffff0000u) == (owner_a7 & 0xffff0000u);
    }
    static void take(Capture &c, uint32_t r24, const Arch &a, Read8 rd, uint32_t base) {
        Capture next; memset(&next, 0, sizeof next);
        next.valid = true; next.pc = r24 - 2; next.base = base; next.extent = EXTENT; next.arch = a;
        const uint32_t code0 = next.pc >= 16 ? next.pc - 16 : 0;
        const uint32_t stack0 = a.a[7] >= 32 ? a.a[7] - 32 : 0;
        for (unsigned i = 0; i < sizeof next.code; ++i) {
            uint8_t v; if (rd && rd(code0 + i, &v)) { next.code[i] = v; next.code_valid[i / 64] |= 1ULL << (i % 64); }
        }
        for (unsigned i = 0; i < sizeof next.stack; ++i) {
            uint8_t v; if (rd && rd(stack0 + i, &v)) { next.stack[i] = v; next.stack_valid[i / 64] |= 1ULL << (i % 64); }
        }
        c = next; // publish only after the complete local snapshot is assembled
    }
    static void dump(FILE *f, const char *name, const Capture &c) {
        if (!c.valid) { fprintf(f, "[POST-SWEEP-CALLER] %s=NOT-CAPTURED\n", name); return; }
        unsigned cv = 0, sv = 0;
        for (unsigned i=0;i<80;i++) cv += !!(c.code_valid[i/64] & (1ULL<<(i%64)));
        for (unsigned i=0;i<160;i++) sv += !!(c.stack_valid[i/64] & (1ULL<<(i%64)));
        fprintf(f, "[POST-SWEEP-CALLER] %s pc=%08x base=%08x extent=%x "
                "d=%08x,%08x,%08x,%08x,%08x,%08x,%08x,%08x "
                "a=%08x,%08x,%08x,%08x,%08x,%08x,%08x,%08x sr=%04x "
                "code_start=%08x code=%u/80 stack_start=%08x stack=%u/160%s\n",
                name, c.pc, c.base, c.extent,
                c.arch.d[0], c.arch.d[1], c.arch.d[2], c.arch.d[3],
                c.arch.d[4], c.arch.d[5], c.arch.d[6], c.arch.d[7],
                c.arch.a[0], c.arch.a[1], c.arch.a[2], c.arch.a[3],
                c.arch.a[4], c.arch.a[5], c.arch.a[6], c.arch.a[7], c.arch.sr,
                c.pc >= 16 ? c.pc - 16 : 0, cv,
                c.arch.a[7] >= 32 ? c.arch.a[7] - 32 : 0, sv,
                (cv == 80 && sv == 160) ? "" : " READ-FAIL");
        fprintf(f, "[POST-SWEEP-CALLER] %s code-bytes=", name);
        for (unsigned i=0;i<80;i++) fprintf(f, "%s%02x", (c.code_valid[i/64]&(1ULL<<(i%64)))?"":"??", c.code[i]);
        fprintf(f, "\n[POST-SWEEP-CALLER] %s stack-bytes=", name);
        for (unsigned i=0;i<160;i++) fprintf(f, "%s%02x", (c.stack_valid[i/64]&(1ULL<<(i%64)))?"":"??", c.stack[i]);
        fputc('\n', f);
    }
    Phase phase_; uint32_t base_;
    uint64_t observations_, return_hits_, derive_tries_, derive_reject_;
    Capture outside_, bridge_, reentry_;
};
}
#endif
