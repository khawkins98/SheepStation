/* T-F6 unit test: MMIO_APERTURE must NOT extend the trap hull.
 *
 * Design contract (Task B):
 *   MMIOBusRegister(base, size, MMIO_APERTURE, dev) records the aperture in
 *   a separate registry and does NOT modify mmio_bus_lo/mmio_bus_hi or add
 *   to the region dispatch table.  MMIOBusInRange(aperture_addr) must return
 *   false so that the Mach fault handler does not intercept guest writes to
 *   the framebuffer.
 *
 * This test FAILS before Task B (current mmio_bus.cpp extends the hull for
 * all kinds unconditionally) and PASSES after Task B fixes that.
 *
 * Build: make -C SheepShaver/src/machine test_mmio_aperture
 * Run:   ./SheepShaver/src/machine/test_mmio_aperture
 */

#include "mmio_bus.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int n_pass = 0, n_fail = 0;
#define CHECK(label, cond) do { \
    if (cond) { n_pass++; } \
    else { n_fail++; fprintf(stderr, "FAIL: %s\n", label); } \
} while (0)

static uint64_t nop_read(void *, uint32_t, unsigned) { return 0; }
static void     nop_write(void *, uint32_t, unsigned, uint64_t) {}

int main()
{
    static const MMIODevice trapped_dev = { "macio-stub", 0, nop_read, nop_write, 0 };
    static const MMIODevice aperture_dev = { "fb-aperture", 0, nop_read, nop_write, 0 };
    static const MMIODevice sparse_dev = { "display-control", 0, nop_read, nop_write, 0 };

    /* --- Baseline: register trapped, aperture, and sparse BAR before activation --- */
    CHECK("register trapped ok",
          MMIOBusRegister(0xF3000000, 0x80000, MMIO_TRAPPED, &trapped_dev));
    uint32_t hull_lo_before = mmio_bus_lo;
    uint32_t hull_hi_before = mmio_bus_hi;
    CHECK("hull covers trapped region (lo)",  hull_lo_before == 0xF3000000);
    CHECK("hull covers trapped region (hi)",  hull_hi_before == 0xF3080000);

    /* --- Register MMIO_APERTURE at 0x81000000 (16 MB) --- */
    CHECK("register aperture ok",
          MMIOBusRegister(0x81000000, 16 * 1024 * 1024, MMIO_APERTURE, &aperture_dev));

    /* Hull must be UNCHANGED — aperture does not extend the trap range. */
    CHECK("hull lo unchanged after aperture", mmio_bus_lo == hull_lo_before);
    CHECK("hull hi unchanged after aperture", mmio_bus_hi == hull_hi_before);

    /*
     * A trapped control BAR immediately above the framebuffer must be sparse:
     * it is intercepted, but it does not turn the 0x82001000..0xf3000000 gap
     * into device space or alter the established MacIO hull.
     */
    CHECK("register sparse BAR ok",
          MMIOBusRegister(0x82000000, 0x1000,
                          MMIO_TRAPPED_SPARSE, &sparse_dev));
    CHECK("hull lo unchanged after sparse BAR", mmio_bus_lo == hull_lo_before);
    CHECK("hull hi unchanged after sparse BAR", mmio_bus_hi == hull_hi_before);

    MMIOBusActivate();
    CHECK("post-activation register refused",
          !MMIOBusRegister(0x83000000, 0x1000, MMIO_APERTURE, &aperture_dev));

    CHECK("InRange: trapped addr",   MMIOBusInRange(0xF3040000));
    CHECK("InRange: below hull",    !MMIOBusInRange(0xF2FFFFFF));

    /* InRange must return false for aperture addresses. */
    CHECK("InRange: aperture base is false",  !MMIOBusInRange(0x81000000));
    CHECK("InRange: aperture mid  is false",  !MMIOBusInRange(0x81400000));
    CHECK("InRange: aperture last is false",  !MMIOBusInRange(0x81FFFFFF));

    /* Trapped region still dispatches normally. */
    CHECK("InRange: trapped still true",  MMIOBusInRange(0xF3040000));

    /* Aperture address must not appear in the region dispatch table. */
    CHECK("Lookup: aperture base not found", MMIOBusLookup(0x81000000) < 0);
    MMIOResolvedSpan aperture_span;
    CHECK("Classify: aperture remains ordinary memory",
          MMIOBusClassifySpan(0x81000000, 4, &aperture_span) == MMIO_SPAN_ABSENT);

    CHECK("InRange: sparse BAR base true", MMIOBusInRange(0x82000000));
    CHECK("InRange: sparse BAR last true", MMIOBusInRange(0x82000fff));
    CHECK("InRange: immediately after BAR false", !MMIOBusInRange(0x82001000));
    CHECK("InRange: middle of gap false", !MMIOBusInRange(0xa0000000));
    CHECK("Lookup: sparse BAR found", MMIOBusLookup(0x82000000) >= 0);

    if (n_fail == 0)
        printf("RESULT: ALL PASS (%d checks)\n", n_pass);
    else
        printf("RESULT: %d FAIL  %d pass\n", n_fail, n_pass);

    return n_fail ? 1 : 0;
}
