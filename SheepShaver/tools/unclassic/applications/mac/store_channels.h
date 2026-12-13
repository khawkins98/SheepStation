#ifndef UNCLASSIC_STORE_CHANNELS_H
#define UNCLASSIC_STORE_CHANNELS_H

// Original 22-pixel channel illustrations. Use opaque runs of colour
// rather than pictures, external icon files or a second resource fork.
// Keep outlines and the active rule legible even in low-colour modes.
static void channels(int current)
{
    const RGBColor ink = {0x2222, 0x3333, 0x5555};
    const RGBColor blue = {0x4444, 0x7777, 0xcccc};
    const RGBColor sky = {0xaaaa, 0xdddd, 0xffff};
    const RGBColor gold = {0xffff, 0xc000, 0x4444};
    const RGBColor brown = {0x9999, 0x5555, 0x1111};
    const RGBColor white = {0xffff, 0xffff, 0xffff};
    const RGBColor silver = {0xdddd, 0xdddd, 0xdddd};
    const RGBColor shadow = {0x8888, 0x8888, 0x8888};
    const RGBColor green = {0x1111, 0x7777, 0x3333};
    const RGBColor active = {0x2222, 0x4444, 0x8888};

    shade(0, 0, 528, 56, silver);
    for (int i = 0; i < 4; i++) {
        int x = 16 + 127 * i;
        if (i) {
            shade(x-7, 5, x-6, 51, shadow);
            shade(x-6, 5, x-5, 51, white);
        }
        if (i == current) {
            shade(x, 2, x+114, 55, (RGBColor){0xbbbb, 0xcccc, 0xeeee});
            shade(x, 2, x+114, 3, shadow);
            shade(x, 2, x+1, 55, shadow);
            shade(x+113, 3, x+114, 55, white);
            shade(x, 52, x+114, 55, active);
        }
    }
    shade(0, 55, 528, 56, shadow);

    // Featured: a gold award with a folded blue ribbon.
    shade(66, 14, 80, 26, ink);
    shade(67, 16, 79, 25, blue);
    shade(70, 5, 76, 22, brown);
    shade(67, 7, 79, 20, brown);
    shade(65, 10, 81, 17, brown);
    shade(68, 8, 78, 19, gold);
    shade(66, 11, 80, 16, gold);
    shade(71, 6, 75, 21, gold);
    shade(69, 10, 71, 16, white);
    shade(67, 12, 73, 14, white);

    // Browse: a magnifying glass with a stepped handle.
    for (int i = 0; i < 8; i++) shade(201+i, 15+i, 205+i, 19+i, ink);
    shade(192, 7, 204, 19, ink);
    shade(195, 5, 201, 21, ink);
    shade(190, 10, 206, 16, ink);
    shade(193, 8, 203, 18, sky);
    shade(196, 6, 200, 20, sky);
    shade(191, 11, 205, 15, sky);
    shade(194, 10, 196, 14, white);
    shade(196, 8, 200, 10, white);

    // Installed: a monitor with a dark check mark.
    shade(322, 20, 332, 24, ink);
    shade(319, 24, 335, 26, ink);
    shade(316, 6, 338, 22, ink);
    shade(317, 7, 337, 21, silver);
    shade(319, 8, 335, 19, shadow);
    shade(320, 9, 335, 19, white);
    for (int i = 0; i < 4; i++) shade(322+i, 13+i, 324+i, 15+i, green);
    for (int i = 0; i < 7; i++) shade(326+i, 16-i, 328+i, 18-i, green);

    // Packages: a sealed parcel with a shipping label.
    shade(444, 7, 464, 25, brown);
    shade(445, 8, 463, 24, gold);
    shade(445, 8, 463, 12, (RGBColor){0xffff, 0xeeee, 0xaaaa});
    shade(444, 12, 464, 13, brown);
    shade(452, 8, 456, 24, brown);
    shade(454, 8, 455, 24, white);
    shade(446, 15, 451, 20, white);
    shade(447, 16, 450, 17, ink);
    shade(447, 18, 449, 19, ink);
}
#endif
