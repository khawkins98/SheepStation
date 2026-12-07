#ifndef WP4_PATH_CENSUS_H
#define WP4_PATH_CENSUS_H
#include <cstdint>
#include "wp4_context_native.h"

namespace wp4_path_census {
// Separate from the full-switch ABI: a retired fast-tail load proves its
// supplier, not the branch that arrived here or the selected task's identity.
struct Site { uint32_t pc, word; };
constexpr Site sites[]={{0x00f24478,0x837f0064},{0x00f2448c,0x814600fc},{0x00f24520,0x80210004}};
constexpr uint32_t attempt_cap=512, window_cap=4;
inline int site_at(uint32_t pc) {
    for (int i=0;i<3;++i) if (sites[i].pc==pc) return i;
    return -1;
}
inline uint32_t custody_refusal(uint32_t pc,uint32_t opcode,uint32_t word,
    uint64_t epoch,uint64_t now,uint64_t before,uint64_t after) {
    using namespace wp4_context_native;
    int n=site_at(pc);
    return (n<0 || opcode!=sites[n].word ? source:0u) |
        (word!=access_word(opcode) ? wp4_context_native::access:0u) |
        (epoch==UINT64_MAX || epoch!=now ? generation:0u) |
        (before==UINT64_MAX || before!=after ? fault:0u);
}
struct Sample {
    uint32_t seen=0,refused=0,kdp=0,pc_ea=0,pc=0,sp_ea=0,sp=0;
    bool invalid=false;
    void observe(int n,uint32_t opcode,uint32_t ea,uint32_t value,uint32_t live_kdp) {
        if (n<0 || n>=3 || opcode!=sites[n].word || (seen&(1u<<n)) ||
            !live_kdp || (live_kdp&3u) || live_kdp>UINT32_MAX-4u ||
            (kdp && kdp!=live_kdp) || (ea&3u)) { invalid=true;return; }
        kdp=live_kdp;
        // The common SP load is independent evidence. A PC load before the
        // positive arrival, or an arrival after SP, cannot become a fast join.
        if ((n==1 && !(seen&1u)) || (n==0 && seen) || (n==1 && (seen&4u))) invalid=true;
        seen|=1u<<n;
        if (n==1) { pc_ea=ea;pc=value; }
        if (n==2) { sp_ea=ea;sp=value; }
    }
    const char *form(bool full) const {
        return (seen&1u) ? (full?"ambiguous":"fast-arrival") : (full?"full-switch":"unknown");
    }
    const char *supplier(bool scope,bool full,uint32_t resume_pc,uint32_t resume_sp,bool saturated) const {
        if (!scope || invalid || refused || saturated) return "unmeasured";
        if ((seen&2u) && pc!=resume_pc) return "contradictory";
        if ((seen&4u) && (sp_ea!=kdp+4u || sp!=resume_sp)) return "contradictory";
        if (full && (seen&1u)) return "unmeasured";
        if (full) return "full-switch-positive";
        return seen==7u ? "fast-tail-suppliers-joined":"unknown";
    }
};
}
#endif
