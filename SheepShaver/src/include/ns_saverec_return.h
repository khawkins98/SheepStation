#pragma once

#include <cstdint>

namespace saverec_return {

// A stamp is supplied by the CPU owner. Epoch changes retire a pending join
// when a delivered exception or a covered mapping change breaks its interval.
struct Stamp {
    uintptr_t owner;
    uint64_t epoch;
    uint32_t sp;

    bool same_scope(Stamp other) const {
        return owner && owner == other.owner && epoch == other.epoch;
    }
};

struct Bitmap {
    uint32_t physical;
    uint32_t exists;
    uint32_t inuse;
};

struct Join {
    Stamp unwind;
    Bitmap before;
    uint32_t after;
    uint32_t bit;
    uint32_t restored_sp;
    uint32_t lr;
    uint32_t next_pc;
};

// Selected v02.28 route. Release admission and completion use two distinct
// observations of the vetted physical bitmap. Callers retain other routes
// and missing callbacks as unmeasured rather than imputing a release.
class Tracker {
public:
    void begin(Stamp stamp, Bitmap bitmap, uint32_t bit, uint32_t operand) {
        reset();
        if (!stamp.owner || !stamp.sp || stamp.sp > UINT32_MAX - frame_size ||
            !bitmap.physical || !bit || (bit & (bit - 1u)) || !(bitmap.exists & bit) ||
            (bitmap.inuse & ~bitmap.exists) || !(bitmap.inuse & bit) ||
            (bitmap.inuse & ~bit) != operand)
            return;
        join_ = {stamp, bitmap, operand, bit, stamp.sp + frame_size, 0, 0};
        stage_ = Stage::before;
    }

    bool readback(Stamp stamp, Bitmap bitmap) {
        const bool match = stage_ == Stage::before && join_.unwind.same_scope(stamp) &&
                           stamp.sp == join_.unwind.sp &&
                           bitmap.physical == join_.before.physical &&
                           bitmap.exists == join_.before.exists &&
                           bitmap.inuse == join_.after;
        stage_ = match ? Stage::cleared : Stage::idle;
        return match;
    }

    void tail(Stamp stamp, uint32_t lr) {
        if (!restored(stamp, Stage::cleared)) {
            reset();
            return;
        }
        join_.lr = lr;
        stage_ = Stage::tail;
    }

    void branch(Stamp stamp, uint32_t lr, uint32_t ctr) {
        if (!restored(stamp, Stage::tail) || lr != join_.lr ||
            (ctr & 1u) || (ctr & ~3u) != covered_target) {
            reset();
            return;
        }
        stage_ = Stage::branch;
    }

    bool entered(Stamp stamp, uint32_t pc, uint32_t lr, Join &out) {
        const bool match = restored(stamp, Stage::branch) &&
                           pc == covered_target && lr == join_.lr;
        if (match) {
            join_.next_pc = pc;
            out = join_;
        }
        reset();
        return match;
    }

    void reset() { stage_ = Stage::idle; }

private:
    static constexpr uint32_t frame_size = 0x318u;
    static constexpr uint32_t covered_target = 0x6806c410u;
    enum class Stage { idle, before, cleared, tail, branch };
    Stage stage_ = Stage::idle;
    Join join_{};

    bool restored(Stamp stamp, Stage stage) const {
        return stage_ == stage && join_.unwind.same_scope(stamp) &&
               stamp.sp == join_.restored_sp;
    }
};

} // namespace saverec_return
