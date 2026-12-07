/* Independent host calculation of the specified 32-bit pattern/digest.
 * This reads no guest buffer or receipt. Compile with a native C compiler.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>

int main(int argc, char **argv)
{
    uint32_t seed, hash = UINT32_C(2166136261), index = UINT32_C(75497472);
    char first[9];
    size_t j;
    if (argc != 2 || strlen(argv[1]) != 16) return 2;
    for (j = 0; j < 16; ++j)
        if (!strchr("0123456789abcdef", argv[1][j])) return 2;
    memcpy(first, argv[1], 8);
    first[8] = 0;
    seed = (uint32_t)strtoul(first, NULL, 16);
    while (index) {
        uint32_t value = --index ^ seed;
        value = (value ^ (value >> 16)) * UINT32_C(0x7feb352d);
        value = (value ^ (value >> 15)) * UINT32_C(0x846ca68b);
        value ^= value >> 16;
        hash = (hash ^ value) * UINT32_C(16777619);
    }
    printf("%08" PRIx32 "\n", hash);
    return 0;
}
