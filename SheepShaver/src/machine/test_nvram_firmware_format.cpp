#include "nvram_firmware_format.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <limits>
using namespace ns_nvram_firmware;
static unsigned checks;
#define CHECK(x) do { ++checks; assert(x); } while (0)
namespace reference {
// Independent test-only client specification, derived from exact v02.28 plugin
// PCs +10..58/+5c..1f0/+1f4..2b4/+338..368. Not production code or ROM execution.
uint32_t word(const Bytes &b, size_t p) {
    return uint32_t(b.at(p)) << 24 | uint32_t(b.at(p+1)) << 16 |
           uint32_t(b.at(p+2)) << 8 | b.at(p+3);
}
void word(Bytes &b, size_t p, uint32_t v) {
    for (int i = 3; i >= 0; --i) { b.at(p+i) = uint8_t(v); v >>= 8; }
}
unsigned units(const Bytes &b, size_t p) { return b.at(p+2)*256u + b.at(p+3); }
uint8_t checksum(const Bytes &b, size_t p) {
    uint8_t sum = 0;
    for (size_t i = 0; i != 16; ++i) {
        const uint8_t next = uint8_t(sum + (i == 1 ? 0 : b.at(p+i)));
        sum = uint8_t(next + (next < sum ? 1 : 0));
    }
    return sum;
}
uint32_t adler(const Bytes &b, size_t p) {
    uint32_t lo = 1, hi = 0;
    size_t remaining = 8192 - 20, i = p + 20;
    while (remaining) {
        const size_t n = std::min(remaining, size_t(5000));
        for (size_t j = 0; j < n; ++j) { lo += b.at(i++); hi += lo; }
        lo %= 65521; hi %= 65521; remaining -= n;
    }
    return hi << 16 | lo;
}
uint32_t validate(const Bytes &b, size_t p) {
    if (b.at(p) != 0x5a || b.at(p+1) != checksum(b,p) ||
        word(b,p+16) != adler(b,p)) return 0;
    return word(b,p+20);
}
size_t selected(const Bytes &b) {
    // Exact classic plugin chooses A on a tie; public Apple OS X chooses B.
    return validate(b,8192) > validate(b,0) ? 8192 : 0;
}
struct Scan {
    enum Kind { found, created, fallback, outside_admitted_control } kind;
    size_t payload;
    std::vector<size_t> reads, writes;
};
// Bounded transcription of Trampoline201314..2015e0 valid-header/free-partition
// path. Invalid checksum repair branch is NOT modeled as a safe ROM refusal.
// Zero length/short read stop this test harness; real code's behavior is not
// claimed for them. The finite formatter always produces valid bounded headers.
Scan trampoline(Bytes &b) {
    Scan s{Scan::outside_admitted_control, 0, {}, {}};
    if (b.size() != 8192) return s;
    size_t pos = 0, candidate = size_t(-1);
    unsigned remainder = 0xffff;
    for (unsigned steps = 0; steps < 512 && pos < b.size(); ++steps) {
        if (pos > b.size() - 16) return s;
        s.reads.push_back(pos);
        const uint8_t c = checksum(b,pos);
        if (!c || c != b[pos+1]) return s;
        if (b[pos] == 0xa0 && !std::memcmp(&b[pos+4], "APL,MacOS75", 12)) {
            s.kind = Scan::found; s.payload = pos+16; return s;
        }
        const unsigned len = units(b,pos);
        if (b[pos] == 0x7f && len >= 0x51 && len-0x51 < remainder) {
            candidate = pos; remainder = len-0x51;
        }
        if (!len) return s;
        pos += len*16u;
    }
    if (pos < b.size()) return s;
    if (candidate == size_t(-1)) {
        s.kind = Scan::fallback; s.payload = 0x1400; return s;
    }
    // The admitted free partition must fit before any simulated OF write.
    if (candidate + (0x51u+remainder)*16 > b.size()) return s;
    //201154 sets signature, zero checksum, size+1 and strcpy(name); it leaves
    // untouched tail bytes in the existing 16-byte header. Preserve those here.
    std::array<uint8_t,16> header;
    std::copy(b.begin()+s.reads.back(), b.begin()+s.reads.back()+16, header.begin());
    header[0] = 0xa0; header[1] = 0; header[2] = 0; header[3] = 0x51;
    std::memcpy(header.data()+4, "APL,MacOS75", 12);
    Bytes h(header.begin(),header.end()); h[1] = checksum(h,0);
    std::copy(h.begin(),h.end(),b.begin()+candidate); s.writes.push_back(candidate);
    if (remainder) {
        h[0]=0x7f; h[1]=0; h[2]=uint8_t(remainder>>8); h[3]=uint8_t(remainder);
        std::fill(h.begin()+4,h.end(),0x77); h[1]=checksum(h,0);
        std::copy(h.begin(),h.end(),b.begin()+candidate+0x510);
        s.writes.push_back(candidate+0x510);
    }
    s.kind=Scan::created; s.payload=candidate+16; return s;
}
}
static void refused(CreationContext c, uint32_t v, const Bytes &input, FormatResult expected) {
    const Bytes original=input;
    Bytes output{3,1,4,1,5}; const Bytes sentinel=output;
    CHECK(format_new_device(c,v,input,output)==expected);
    CHECK(input==original && output==sentinel);
    output=input;
    CHECK(format_new_device(c,v,output,output)==expected && output==original);
}
int main() {
    Bytes erased(image_bytes,0xff), result{1};
    const Bytes original=erased;
    CHECK(format_new_device(CreationContext::new_device,1,erased,result)==FormatResult::ok);
    CHECK(erased==original && result.size()==image_bytes);
    CHECK(reference::validate(result,0)==1 && reference::validate(result,8192)==0);
    CHECK(reference::selected(result)==0);
    CHECK(reference::units(result,0)==2 && reference::units(result,0x20)==0xc1 &&
          reference::units(result,0xc30)==0x13d);
    CHECK(!std::memcmp(&result[4],"NewSheep\0\0\0\0",12));
    CHECK(!std::memcmp(&result[0x24],"common\0\0\0\0\0\0",12));
    CHECK(!std::memcmp(&result[0xc34],"free\0\0\0\0\0\0\0\0",12));
    CHECK(reference::word(result,20)==1 && reference::word(result,24)==0 && reference::word(result,28)==0);
    for (size_t i=0x30; i<0xc30; ++i) CHECK(result[i]==0);
    for (size_t i=0xc40; i<8192; ++i) CHECK(result[i]==0);
    for (size_t i=8192; i<image_bytes; ++i) CHECK(result[i]==0xff);
    Bytes repeat; CHECK(format_new_device(CreationContext::new_device,1,erased,repeat)==FormatResult::ok && repeat==result);
    Bytes alias=erased; CHECK(format_new_device(CreationContext::new_device,1,alias,alias)==FormatResult::ok && alias==result);

    // A low-bit flip witnesses every metadata/data byte in the validator domain.
    // CHRP checksum itself and Adler cover different regions and must both matter.
    for (size_t i=0; i<8192; ++i) {
        Bytes bad=result; bad[i]^=1;
        CHECK(reference::validate(bad,0)==0);
    }
    Bytes tied=result; std::copy(result.begin(),result.begin()+8192,tied.begin()+8192);
    CHECK(reference::selected(tied)==0);
    reference::word(tied,8192+20,2); reference::word(tied,8192+16,reference::adler(tied,8192));
    CHECK(reference::selected(tied)==8192);

    Bytes logical(result.begin(),result.begin()+8192), prior=logical;
    auto scan=reference::trampoline(logical);
    CHECK(scan.kind==reference::Scan::created && scan.payload==0xc40);
    CHECK(scan.reads==std::vector<size_t>({0,0x20,0xc30}));
    CHECK(scan.writes==std::vector<size_t>({0xc30,0x1140}));
    CHECK(logical[0xc30]==0xa0 && reference::units(logical,0xc30)==0x51);
    CHECK(!std::memcmp(&logical[0xc34],"APL,MacOS75",12));
    CHECK(logical[0x1140]==0x7f && reference::units(logical,0x1140)==0xec);
    CHECK(logical[0xc31]==reference::checksum(logical,0xc30));
    CHECK(logical[0x1141]==reference::checksum(logical,0x1140));
    for (size_t i=0; i<8192; ++i)
        if (!(i>=0xc30 && i<0xc40) && !(i>=0x1140 && i<0x1150)) CHECK(logical[i]==prior[i]);
    auto again=reference::trampoline(logical);
    CHECK(again.kind==reference::Scan::found && again.payload==0xc40 && again.writes.empty());
    // Real firmware bank-commit remains a later prerequisite: raw OF writes
    // invalidate the stored Adler. This test must not manufacture completion.
    CHECK(reference::validate(logical,0)==0);
    Bytes blank(8192,0xff), unchanged=blank;
    auto negative=reference::trampoline(blank);
    CHECK(negative.kind==reference::Scan::fallback && negative.payload==0x1400 && blank==unchanged);
    Bytes swallowed=prior; swallowed[2]=2; swallowed[3]=0;
    swallowed[1]=reference::checksum(swallowed,0);
    reference::word(swallowed,16,reference::adler(swallowed,0));
    CHECK(reference::validate(swallowed,0)==1);
    negative=reference::trampoline(swallowed);
    CHECK(negative.kind==reference::Scan::fallback && negative.writes.empty());
    Bytes malformed=prior; malformed[2]=malformed[3]=0; malformed[1]=reference::checksum(malformed,0);
    CHECK(reference::trampoline(malformed).kind==reference::Scan::outside_admitted_control);
    malformed=prior; malformed[1]^=1;
    CHECK(reference::trampoline(malformed).kind==reference::Scan::outside_admitted_control);
    malformed=prior; malformed[0xc32]=0xff; malformed[0xc33]=0xff;
    malformed[0xc31]=reference::checksum(malformed,0xc30);
    CHECK(reference::trampoline(malformed).kind==reference::Scan::outside_admitted_control);
    malformed.resize(8191);
    CHECK(reference::trampoline(malformed).kind==reference::Scan::outside_admitted_control);

    // No input pattern can create permission. Missing/corrupt provenance is
    // unknown. Interrupted creation and an ordinary update are separately denied.
    for (auto c : {CreationContext::unknown,CreationContext::existing,CreationContext::recovery,
                   CreationContext::interrupted_creation,CreationContext::update,
                   static_cast<CreationContext>(99)}) {
        refused(c,1,erased,FormatResult::authority);
        refused(c,1,result,FormatResult::authority);
        refused(c,1,Bytes(image_bytes,0),FormatResult::authority);
    }
    for (uint32_t v : {0u,2u,std::numeric_limits<uint32_t>::max()})
        refused(CreationContext::new_device,v,erased,FormatResult::version);
    for (size_t n : {size_t(0),size_t(1),image_bytes-1,image_bytes+1})
        refused(CreationContext::new_device,1,Bytes(n,0xff),FormatResult::size);
    refused(CreationContext::new_device,1,result,FormatResult::not_erased);
    refused(CreationContext::new_device,1,Bytes(image_bytes,0),FormatResult::not_erased);
    // Every position, including the other bank, can veto creation. A single
    // black/invalid/user byte is never normalized into a launchable bank.
    for (size_t i=0; i<image_bytes; ++i) {
        Bytes changed=erased; changed[i]=0;
        refused(CreationContext::new_device,1,changed,FormatResult::not_erased);
    }
    printf("NVRAM firmware format: %u checks PASS (pure virtual policy; no guest claim)\n",checks);
}
