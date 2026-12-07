/* Independent native-host digest. Reads neither guest buffer nor receipt.
 * argv: fresh sixteen-lowercase-hex nonce, exact decimal allocation bytes.
 */
#include <stdint.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

int main(int argc, char **argv)
{
    uint32_t seed, hash = UINT32_C(2166136261), index;
    unsigned long bytes;
    char first[9], *end;
    size_t j;
    if (argc != 3 || strlen(argv[1]) != 16 || !argv[2][0]) return 2;
    for (j = 0; j < 16; ++j)
        if (!strchr("0123456789abcdef", argv[1][j])) return 2;
    if (argv[2][0] == '0' && argv[2][1]) return 2;
    for (j = 0; argv[2][j]; ++j)
        if (argv[2][j] < '0' || argv[2][j] > '9') return 2;
    errno = 0;
    bytes = strtoul(argv[2], &end, 10);
    if (errno || *end || !bytes || bytes > UINT32_C(0x40000000) || (bytes & 0xfff)) return 2;
    memcpy(first, argv[1], 8);
    first[8] = 0;
    seed = (uint32_t)strtoul(first, NULL, 16);
    index = (uint32_t)(bytes / 4);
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
