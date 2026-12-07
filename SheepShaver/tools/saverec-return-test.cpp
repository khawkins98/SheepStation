#include "ns_saverec_return.h"

#include <cassert>
#include <cstdio>

int main()
{
    using namespace saverec_return;
    // Synthetic CPU, bitmap and epoch. Frame offsets use the measured QEMU
    // continuation shape, independent of any NewSheep lifetime claim.
    const Stamp unwind{1, 4, 0x07d110c8};
    const Stamp restored{1, 4, 0x07d113e0};
    const Bitmap before{0x68fff0ec, 0xfe000000, 0xe0000000};
    const Bitmap after{0x68fff0ec, 0xfe000000, 0xc0000000};
    const uint32_t bit = 0x20000000, lr = 0x6806e244, target = 0x6806c410;

    Tracker tracker;
    Join out{};
    tracker.begin(unwind, before, bit, after.inuse);
    assert(tracker.readback(unwind, after));
    tracker.tail(restored, lr);
    tracker.branch(restored, lr, target);
    assert(tracker.entered(restored, target, lr, out));
    assert(out.bit == bit && out.before.inuse == 0xe0000000 && out.after == 0xc0000000);
    assert(!tracker.entered(restored, target, lr, out));

    // A pending branch can never be supplied by a later generation, and
    // the null-record route cannot join without an observed clear.
    tracker.tail(restored, lr);
    tracker.branch(restored, lr, target);
    assert(!tracker.entered(restored, target, lr, out));
    tracker.begin(unwind, before, bit, after.inuse);
    assert(!tracker.readback(unwind, before));
    tracker.begin(unwind, before, bit, after.inuse);
    assert(!tracker.readback(unwind, {after.physical + 4, after.exists, after.inuse}));
    tracker.begin(unwind, before, bit, after.inuse);
    assert(!tracker.readback({unwind.owner, 5, unwind.sp}, after));
    tracker.begin(unwind, before, bit, after.inuse);
    assert(tracker.readback(unwind, after));
    tracker.tail(restored, lr);
    tracker.branch(restored, lr, target | 1);
    assert(!tracker.entered(restored, target, lr, out));
    tracker.begin(unwind, before, bit, after.inuse);
    assert(tracker.readback(unwind, after));
    tracker.tail(restored, lr);
    tracker.branch(restored, lr, target);
    assert(!tracker.entered({2, restored.epoch, restored.sp}, target, lr, out));
    // Multi-bit mask, wrong operand, unrestored SP, and wrong entry PC must refuse.
    tracker.begin(unwind, before, 0x60000000u, 0x80000000u);
    assert(!tracker.readback(unwind, {after.physical, after.exists, 0x80000000u}));
    tracker.begin(unwind, before, bit, before.inuse);
    assert(!tracker.readback(unwind, before));
    tracker.begin(unwind, before, bit, after.inuse);
    assert(tracker.readback(unwind, after));
    tracker.tail(unwind, lr);
    tracker.branch(restored, lr, target);
    assert(!tracker.entered(restored, target, lr, out));
    tracker.begin(unwind, before, bit, after.inuse);
    assert(tracker.readback(unwind, after));
    tracker.tail(restored, lr);
    tracker.branch(restored, lr, target);
    assert(!tracker.entered(restored, target + 4u, lr, out));
    std::puts("PASS: selected release/readback/arena-continuation join and refusal controls");
}
