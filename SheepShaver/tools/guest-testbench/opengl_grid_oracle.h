#ifndef SHEEPSTATION_OPENGL_GRID_ORACLE_H
#define SHEEPSTATION_OPENGL_GRID_ORACLE_H

/* SheepRazor #70 (Isaac Braud, GPL-2.0-or-later) inspired the workload.
 * Derive the last writer without replaying the guest's binding sequence. */
enum { grid_textures = 300, grid_cells = 256, grid_draws = 1100 };

static int grid_matches(unsigned frame, unsigned cell, unsigned r, unsigned g, unsigned b)
{
    const unsigned last = cell + grid_cells * ((grid_draws - 1 - cell) / grid_cells);
    const unsigned id = (last + 53 * frame) % grid_textures;
    const unsigned actual[] = {r, g, b};
    for (unsigned i = 0; i < 3; ++i) {
        const unsigned expected = 16 + 32 * ((id >> (3 * i)) & 7);
        if (actual[i] + 2 < expected || actual[i] > expected + 2)
            return 0;
    }
    return 1;
}

#endif
