#include "volume_protocol.h"
#include <assert.h>
#include <string.h>

#define PATH(s) volumePath((const uint8_t *)(s), sizeof(s) - 1)
int main(void)
{
    for (const char *op = "CNWZAF"; *op; ++op) {
        assert(!saveFailed(*op, vOK));
        assert(saveFailed(*op, vIO));
        assert(saveFailed(*op, vDenied));
    }
    assert(!saveFailed('C', vExists) && !saveFailed('N', vExists));
    assert(!saveFailed('R', vIO) && !saveFailed('S', vMissing));
    assert(PATH("") && PATH("Linux Applications/Read Me.txt"));
    assert(PATH("1234567890123456789012345678901"));
    assert(!PATH("12345678901234567890123456789012"));
    assert(!PATH("one//two") && !PATH("a/") && !PATH("/a"));
    assert(!PATH("../a") && !PATH("a/.") && !PATH("a/../b"));
    assert(!PATH(".Sony") && !PATH("one/..two"));
    assert(!PATH("a:b") && !PATH("a\\b") && !PATH("a\0b"));
    assert(!PATH("a\n") && !PATH("\177") && !PATH("\377"));
    uint8_t p[vPath + 1];
    memset(p, 'a', sizeof p);
    for (size_t i = 15; i < vPath; i += 17) p[i] = '/';
    assert(volumePath(p, vPath) && !volumePath(p, sizeof p));

    Request r;
    uint8_t h[vHeader] = {'W', 0, 2, 0, 1, 2, 3, 4, 0, 0, 16, 0};
    assert(requestSize(h, &r) == vHeader + vPath + vChunk);
    assert(r.offset == 0x01020304);
    h[0] = 'R';
    assert(requestSize(h, &r) == vHeader + vPath);
    h[11] = 1;
    assert(!requestSize(h, &r));
    memset(h, 0, sizeof h);
    h[0] = 'N';
    assert(!requestSize(h, &r));
    h[3] = 4;
    assert(requestSize(h, &r) == vHeader + 4);
    h[0] = 'A'; h[11] = 5;
    assert(!requestSize(h, &r));
    h[3] = 0;
    assert(requestSize(h, &r) == vHeader + 5);
    h[5] = 16;
    assert(!requestSize(h, &r));
    memset(h, 0, sizeof h);
    h[0] = 'F';
    assert(requestSize(h, &r) == vHeader);
    h[3] = 1;
    assert(!requestSize(h, &r));
    h[3] = 0;
    h[0] = 'L';
    assert(!requestSize(h, &r));
    h[7] = 1;
    assert(requestSize(h, &r) == vHeader);
    uint8_t probe[vHeader] = {'L', 0, 0, 0, 0x55, 0x43, 0x42, 0x31};
    assert(requestSize(probe, &r) == vHeader && r.offset == vProbe);
    h[0] = 'B';
    assert(!requestSize(h, &r));
    h[11] = vBatch;
    assert(requestSize(h, &r) == vHeader);
    h[11]++;
    assert(!requestSize(h, &r));
    h[11] = 1;
    h[7] = 0;
    assert(!requestSize(h, &r));
    h[6] = 127; h[7] = 255;
    assert(requestSize(h, &r) == vHeader);
    h[11] = 2;
    assert(!requestSize(h, &r));
    h[6] = 0; h[7] = 1; h[11] = 0;
    h[0] = 'Z';
    assert(!requestSize(h, &r));
    h[7] = 0;
    assert(requestSize(h, &r) == vHeader);
    h[2] = 2; h[3] = 1;
    assert(!requestSize(h, &r));
    h[2] = 0; h[1] = 1;
    assert(!requestSize(h, &r));
    h[0] = 'X'; h[1] = 0;
    assert(!requestSize(h, &r));
    assert(writeFits(0, 0, vChunk) && writeFits(10, 5, 6));
    assert(!writeFits(0, 1, 1) && !writeFits(0, UINT32_MAX, 1));
    assert(!writeFits(INT32_MAX, INT32_MAX - 1, 2));
}
