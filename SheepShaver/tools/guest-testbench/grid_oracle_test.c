/* Host-only: replay writes in order independently of the closed-form oracle.
 * cc -std=c99 grid_oracle_test.c -o grid-test && ./grid-test */
#include <assert.h>
#include "opengl_grid_oracle.h"

static unsigned mismatches(unsigned frame, const unsigned ids[256])
{
    unsigned bad = 0;
    for (unsigned cell = 0; cell < 256; ++cell) {
        const unsigned id = ids[cell];
        bad += !grid_matches(frame, cell, 16 + 32 * (id % 8),
                             16 + 32 * (id / 8 % 8), 16 + 32 * (id / 64));
    }
    return bad;
}

int main(void)
{
    unsigned snapshots[2][256] = {{0}};
    for (unsigned f = 0; f < 2; ++f) {
        for (unsigned draw = 0; draw < 1100; ++draw)
            snapshots[f][draw % 256] = (draw + f * 53) % 300;
        assert(mismatches(f, snapshots[f]) == 0);
    }
    assert(mismatches(1, snapshots[0]) == 256);
    assert(mismatches(0, snapshots[1]) == 256);
    snapshots[1][70] = snapshots[0][70];
    assert(mismatches(1, snapshots[1]) == 1);
    return 0;
}
