#include <assert.h>
#include "receive.h"

static Receiver receiver;
static uint32_t display[Pixels];

// Exercise fragmented register transfers, including header and run splits.
static int pair(uint32_t a, uint32_t b)
{
    unsigned char word[8] = {
        a >> 24, a >> 16, a >> 8, a, b >> 24, b >> 16, b >> 8, b
    };
    assert(feed(&receiver, display, word, 3, 0) == 0);
    return feed(&receiver, display, word + 3, 5, 0);
}

static void checkDamage(unsigned left, unsigned top, unsigned right, unsigned bottom)
{
    FrameDamage d = receiver.damage;
    assert(d.left == left && d.top == top && d.right == right && d.bottom == bottom);
}

static void testDamage(void)
{
    // The initial frame must be complete. 192 divides 512 x 384 exactly.
    assert(pair(1, Pixels / 192) == 0);
    for (unsigned i = 0; i < Pixels; i += 192)
        assert(pair(i, 0xc0112233) == (i + 192 == Pixels));
    checkDamage(0, 0, FrameWidth, FrameHeight);
    for (unsigned i = 0; i < Pixels; ++i) assert(display[i] == 0x112233);

    // Sentinels outside changed spans expose any accidental full copy.
    unsigned caret = FrameWidth * 73 + 26;
    display[caret - 1] = display[caret + 4] = display[caret + FrameWidth] = 77;
    assert(pair(2, 3) == 0);
    assert(pair(caret, 0x0200ff00) == 0);
    assert(pair(caret + 3, 0x010000ff) == 0);
    assert(display[caret] == 0x112233 && display[caret + 3] == 0x112233);
    assert(pair(caret + 2 * FrameWidth, 0x010000ff) == 1);
    checkDamage(26, 73, 30, 76);
    assert(display[caret] == 0xff00 && display[caret + 1] == 0xff00);
    assert(display[caret + 2] == 0x112233 && display[caret + 3] == 0xff);
    assert(display[caret + 2 * FrameWidth] == 0xff);
    assert(display[caret - 1] == 77 && display[caret + 4] == 77);
    assert(display[caret + FrameWidth] == 77);

    // One run can wrap, or end exactly at the final pixel.
    assert(pair(3, 2) == 0);
    assert(pair(FrameWidth - 1, 0x03001122) == 0);
    assert(pair(FrameWidth + 4, 0x01003344) == 1);
    checkDamage(0, 0, FrameWidth, 2);
    assert(display[FrameWidth - 1] == 0x1122 && display[FrameWidth] == 0x1122);
    assert(display[FrameWidth + 1] == 0x1122 && display[FrameWidth + 4] == 0x3344);
    assert(pair(4, 1) == 0);
    assert(pair(Pixels - 1, 0x01000001) == 1);
    checkDamage(FrameWidth - 1, FrameHeight - 1, FrameWidth, FrameHeight);
    assert(display[Pixels - 1] == 1);

    // A no-op still advances the revision and needs a footer update.
    assert(pair(5, 0) == 1);
    assert(receiver.seq == 5 && !receiver.damage.right);
    assert(pair(6, 2) == 0);
    assert(pair(caret, 0x01000000) == 0);
    assert(pair(Pixels - 1, 0x02000000) == -1);
    assert(receiver.seq == 5 && display[caret] == 0xff00);
}

// A read can contain the header and several runs. Transport boundaries
// must not expose staged pixels or change the final damage rectangle.
static void testReadBoundaries(void)
{
    const unsigned char delta[] = {
        0,0,0,2, 0,0,0,2,
        0,0,1,255, 2,0,1,2,
        0,0,2,4, 1,0,3,4
    };
    for (size_t width = 1; width <= sizeof delta; ++width) {
        memset(&receiver, 0, sizeof receiver);
        receiver.seq = 1;
        memset(display, 0, sizeof display);
        for (size_t offset = 0; offset < sizeof delta;) {
            size_t count = sizeof delta - offset;
            if (count > width) count = width;
            int result = feed(&receiver, display, delta + offset, count, 0);
            offset += count;
            assert(result == (offset == sizeof delta));
            if (!result) {
                assert(receiver.seq == 1);
                assert(!display[511] && !display[512] && !display[516]);
            }
        }
        assert(receiver.seq == 2 && !receiver.used && !receiver.remaining);
        assert(display[511] == 0x102 && display[512] == 0x102);
        assert(!display[513] && display[516] == 0x304);
        checkDamage(0, 0, FrameWidth, 2);
    }
}

int main(void)
{
    testDamage();
    testReadBoundaries();
    memset(&receiver, 0, sizeof receiver);
    const unsigned char marker[8] = {0,0,0,0,'D','O','N','E'};
    assert(feed(&receiver,display,marker,8,1) == -1);
    receiver.seq = 1;
    assert(feed(&receiver,display,marker,8,0) == -1);
    assert(feed(&receiver,display,marker,3,1) == 0);
    assert(feed(&receiver,display,marker+3,5,1) == editorClosed);
    assert(receiver.seq == 1);
    receiver.remaining = 1;
    assert(feed(&receiver,display,marker,8,1) != editorClosed);
    return 0;
}
