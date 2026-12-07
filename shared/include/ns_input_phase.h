#ifndef NS_INPUT_PHASE_H
#define NS_INPUT_PHASE_H
#include <stdint.h>

// Counts describe host Talk reply assembly, never guest application completion.
struct NSInputPhaseSnapshot {
    uint64_t a, e, d, o, r, talk, epoch, ordinal;
    unsigned p, held;
    bool hardware, valid;
};
// Refuses outside the initialized ADB lifetime. No queues are drained or reset.
extern bool NSInputPhaseEnabled();
extern bool NSInputPhaseSnapshotRead(NSInputPhaseSnapshot *out);

// Pure phase arithmetic shared by the production consumer and offline fixture.
// Pending is a refusal, not a reason to wait for a better sample.
inline const char *ns_input_phase_check(const NSInputPhaseSnapshot &s0,
                                      const NSInputPhaseSnapshot &s1,
                                      uint64_t source, uint64_t consumed) {
    if (!s0.valid || !s1.valid) return "lifetime";
    if (!s0.hardware || !s1.hardware) return "mode-off";
    if (s0.epoch != s1.epoch) return "reset";
    if (s0.p || s1.p) return "pending";
    if (s0.held || s1.held) return "held-key";
    if (s1.ordinal <= s0.ordinal || s1.a < s0.a || s1.e < s0.e ||
        s1.d < s0.d || s1.o < s0.o || s1.r < s0.r || s1.talk < s0.talk)
        return "wrap-order";
    if (s1.talk == s0.talk) return "inactive-talk";
    uint64_t a=s1.a-s0.a, e=s1.e-s0.e, d=s1.d-s0.d,
             o=s1.o-s0.o, r=s1.r-s0.r;
    // Subtraction avoids overflow in the conservation equation's sum.
    if (e>a || a-e!=o || d>e || e-d!=r) return "conservation";
    if (o) return "overflow";
    if (r) return "reset-discard";
    if (source!=consumed || source!=a) return "source-consumer-adb";
    return "accounted";
}
#endif
