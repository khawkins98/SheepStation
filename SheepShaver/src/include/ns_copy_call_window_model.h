#ifndef NS_COPY_CALL_WINDOW_MODEL_H
#define NS_COPY_CALL_WINDOW_MODEL_H
// Pure diagnostic state model. Adapter assertions are inputs, not runtime evidence.
// PRE_RETURN observes bytes before a genuine stock return instruction; it does
// not prove that instruction executed, writer identity, exclusivity or backend PA.
#include <stdint.h>
#include <stddef.h>
#include <string.h>
namespace newsheep { namespace copywindow {
static const size_t capacity = 848;
enum Phase { idle, pending, incomplete, pre_return };
struct Identity {
    uint64_t run, cpu, context, mapping;
    uint32_t depth, lr, msr, sr_hash;
};
inline bool same(const Identity &a, const Identity &b) {
    return a.run==b.run && a.cpu==b.cpu && a.context==b.context &&
        a.mapping==b.mapping && a.depth==b.depth && a.lr==b.lr &&
        a.msr==b.msr && a.sr_hash==b.sr_hash;
}
struct Capture {
    Identity identity;
    uint32_t source, destination, count;
    const uint8_t *source_bytes, *destination_bytes;
    size_t size;
    bool coherent; // Fresh paired snapshot bracket, established independently by adapter.
};
inline size_t prefix_matches(const uint8_t *bytes, const uint8_t *canonical,
                             size_t size, size_t *offset) {
    size_t hits=0;
    for (size_t i=0;i+64<=size;++i) {
        // Reject cheaply before the full comparison; no unaligned typed loads.
        if (bytes[0]==canonical[i] && bytes[1]==canonical[i+1] &&
            bytes[2]==canonical[i+2] && bytes[3]==canonical[i+3] &&
            !memcmp(bytes,canonical+i,64)) { ++hits; if(offset)*offset=i; }
    }
    return hits;
}
struct Model {
    Phase phase;
    Identity owner;
    uint32_t source, destination, count, return_pc;
    int32_t resource_offset;
    size_t captured_size;
    uint8_t before_source[capacity], before_destination[capacity];
    uint8_t after_source[capacity], after_destination[capacity];
    Model(): phase(idle), owner(), source(0), destination(0), count(0),
        return_pc(0), resource_offset(0), captured_size(0), before_source(), before_destination(),
        after_source(), after_destination() {}
    void invalidate() { if (phase==pending) phase=incomplete; }
    bool enter(uint32_t pc, uint32_t op, const Capture &c,
               const uint8_t *canonical, size_t canonical_size,
               bool canonical_hash_verified, unsigned origin=0) {
        // Any recursive entry poisons the one selected window, even if its
        // operands would not match. A later return cannot launder nested work.
        if (phase!=idle) { invalidate(); return false; }
        if (pc!=0x500f4e20u || op!=0x2c850080u || !c.coherent ||
            !canonical_hash_verified || !canonical || !((origin==0 && canonical_size==6022) || (origin==16 && canonical_size==6038)) ||
            !c.source_bytes || !c.destination_bytes || c.count<=128 ||
            c.count>65536 || c.size!=(c.count<capacity ? c.count : capacity) || !c.identity.run ||
            !c.identity.cpu || !c.identity.context || !c.identity.depth ||
            !c.identity.lr || (c.identity.lr&3)) return false;
        const uint64_t se=uint64_t(c.source)+c.count;
        const uint64_t de=uint64_t(c.destination)+c.count;
        if (se>0x100000000ULL || de>0x100000000ULL ||
            !(se<=c.destination || de<=c.source)) return false;
        size_t offset=0;
        const size_t hits=prefix_matches(c.source_bytes,canonical,canonical_size,&offset);
        if (hits!=1 || offset+c.size>canonical_size) return false;
        owner=c.identity; source=c.source; destination=c.destination;
        count=c.count; captured_size=c.size; resource_offset=int32_t(offset)-int32_t(origin);
        memcpy(before_source,c.source_bytes,captured_size);
        memcpy(before_destination,c.destination_bytes,captured_size);
        phase=pending; return true;
    }
    bool before_return(uint32_t pc, uint32_t op, uint32_t cr,
                       const Capture &original_operands_capture) {
        if (phase!=pending) return false;
        const Capture &c=original_operands_capture;
        // ROM vector forward paths converge on beqlr or the tail blr. For
        // beqlr CR0.EQ must be true: visiting a not-taken branch is no endpoint.
        const bool site=(pc==0x500f5080u && op==0x4d820020u) ||
                        (pc==0x500f5098u && op==0x4e800020u);
        if (!site || !c.coherent || !same(owner,c.identity) ||
            c.source!=source || c.destination!=destination || c.count!=count ||
            c.size!=captured_size || !c.source_bytes || !c.destination_bytes) {
            invalidate(); return false;
        }
        // A normal tail-bearing copy visits this valid branch untaken, then
        // reaches the stock tail blr. Do not discard that authentic window.
        if (pc==0x500f5080u && !(cr&0x20000000u)) return false;
        memcpy(after_source,c.source_bytes,captured_size);
        memcpy(after_destination,c.destination_bytes,captured_size);
        return_pc=pc; phase=pre_return; return true;
    }
};
} }
#endif
