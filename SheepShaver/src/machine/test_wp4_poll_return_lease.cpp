#include <cassert>
#include <cstdint>
#include "wp4_poll_return_lease_model.h"
#include <type_traits>
#include <cstdio>
using wp4_poll_return_lease::Identity;
using wp4_poll_return_lease::Lease;

static_assert(!std::is_copy_constructible<Lease>::value, "lease must not copy");
static_assert(!std::is_copy_assignable<Lease>::value, "lease must not copy-assign");
static_assert(!std::is_move_constructible<Lease>::value, "lease must not move");
static_assert(!std::is_move_assignable<Lease>::value, "lease must not move-assign");

int main() {
    const Identity base{1, 2, 3, 1, 4, 5, 6, 7, 8, 0x6806c4f4, 0};
    Lease lease;
    // A raw marker without the post-call transfer cannot qualify a check.
    assert(lease.raw_return(base));
    assert(!lease.consume(base, true));
    assert(lease.raw_return(base));
    assert(lease.normal_return(base, true));
    assert(lease.consume(base, true));
    assert(!lease.consume(base, true));
    // Duplicate transfers cannot mint a second authorization, and a failed
    // new raw return must discard a previously transferred one.
    assert(lease.raw_return(base)); assert(lease.normal_return(base, true));
    assert(!lease.normal_return(base, true)); assert(!lease.consume(base, true));
    assert(lease.raw_return(base)); assert(lease.normal_return(base, true));
    Identity missing = base; missing.owner = 0;
    assert(!lease.raw_return(missing)); assert(!lease.consume(base, true));
    // Body, a new invocation, unsupported paths and longjmp reentry discard it.
    assert(lease.raw_return(base)); lease.body();
    assert(!lease.normal_return(base, true));
    assert(lease.raw_return(base)); lease.invalidate();
    assert(!lease.normal_return(base, true));
    // Each independently sourced identity field is necessary at both joins.
    for (int field = 0; field < 11; ++field) {
        Identity changed = base;
        switch (field) {
        case 0: ++changed.owner; break;
        case 1: ++changed.registers; break;
        case 2: ++changed.scope_serial; break;
        case 3: ++changed.depth; break;
        case 4: ++changed.invocation; break;
        case 5: ++changed.iteration; break;
        case 6: ++changed.allocation_epoch; break;
        case 7: ++changed.flush_generation; break;
        case 8: ++changed.fault_ordinal; break;
        case 9: ++changed.published_pc; break;
        case 10: ++changed.site; break;
        }
        assert(lease.raw_return(base));
        assert(!lease.normal_return(changed, true));
        assert(!lease.consume(base, true));
        assert(lease.raw_return(base)); assert(lease.normal_return(base, true));
        assert(!lease.consume(changed, true));
        assert(!lease.consume(base, true));
    }
    assert(lease.raw_return(base)); assert(!lease.normal_return(base, false));
    assert(lease.raw_return(base)); assert(lease.normal_return(base, true));
    assert(!lease.consume(base, false)); assert(!lease.consume(base, true));
    Identity invalid = base; invalid.fault_ordinal = UINT64_MAX;
    assert(!lease.raw_return(invalid));
    invalid = base; invalid.site = 13; assert(!lease.raw_return(invalid));
    invalid = base; invalid.scope_serial = 0; assert(!lease.raw_return(invalid));
    invalid = base; invalid.owner = 0; assert(!lease.raw_return(invalid));
    invalid = base; invalid.registers = 0; assert(!lease.raw_return(invalid));
    invalid = base; invalid.depth = 0; assert(!lease.raw_return(invalid));
    invalid = base; invalid.invocation = 0; assert(!lease.raw_return(invalid));
    invalid = base; invalid.iteration = 0; assert(!lease.raw_return(invalid));
    invalid = base; invalid.allocation_epoch = 0; assert(!lease.raw_return(invalid));
    // Zero flush is only a supplied value; this fixture cannot establish an
    // allocation or prove whether that generation is appropriate in a guest.
    invalid = base; invalid.flush_generation = 0;
    assert(lease.raw_return(invalid)); assert(lease.normal_return(invalid, true));
    assert(lease.consume(invalid, true));
    std::puts("poll return lease synthetic model: PASS (no production custody)");
}
