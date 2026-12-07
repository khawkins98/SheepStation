#include "nvram_store.h"
#include <cassert>
#include <cstdio>
using namespace ns_nvram;
int main() {
    Snapshot s{"vm-123", 7, {0x10, 0x82, 0, 0xff, 0x39}}, out{"sentinel", 99, {42}};
    Bytes b;
    assert(encode(s, b) == Error::ok);
    assert(decode(b, s.identity, out) == Error::ok && out.payload == s.payload &&
           out.generation == 7);
    for (size_t i = 0; i < b.size(); ++i) {
        Bytes cut(b.begin(), b.begin() + i);
        assert(decode(cut, s.identity, out) != Error::ok);
        Bytes bad = b;
        bad[i] ^= 1;
        assert(decode(bad, s.identity, out) != Error::ok);
    }
    out = Snapshot{"sentinel", 99, {42}};
    Bytes corrupt = b;
    corrupt.back() ^= 1;
    assert(decode(corrupt, s.identity, out) == Error::invalid);
    assert(out.identity == "sentinel" && out.generation == 99 && out.payload == Bytes{42});
    Bytes extra = b;
    extra.push_back(0);
    assert(decode(extra, s.identity, out) != Error::ok);
    assert(decode(b, "other", out) == Error::identity);
    Bytes bad = b;
    bad[11] = 2;
    assert(decode(bad, s.identity, out) == Error::version);
    bad = b;
    bad[19] = 2;
    assert(decode(bad, s.identity, out) == Error::layout);
    s.payload.resize(max_payload);
    assert(encode(s, b) == Error::ok);
    assert(decode(b, s.identity, out) == Error::ok);
    s.payload.push_back(1);
    assert(encode(s, b) == Error::invalid);
    s.payload.clear();
    s.identity = std::string(33, 'x');
    assert(encode(s, b) == Error::invalid);
    puts("PASS nvram image: truncation, every-byte corruption, bounds and identity");
}
