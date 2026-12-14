#ifndef UC_GROUP_READ_H
#define UC_GROUP_READ_H
#include <stdint.h>
#include <string.h>

// The stub returns up to four status-plus-data records. Only a full
// successful record can have a successor. Discard the whole group on
// failure because retrying a partially consumed stream would lose sync.
enum { groupParts = 4, partBytes = 24, groupBytes = groupParts * partBytes };
typedef struct {
    uint32_t status;
    unsigned char data[partBytes];
} ReadPart;
_Static_assert(sizeof(ReadPart)==28, "68k result stride");

static int unpackGroup(unsigned char out[groupBytes], const ReadPart parts[groupParts])
{
    unsigned total = 0;
    for (unsigned i=0; i<groupParts; ++i) {
        uint32_t status = parts[i].status;
        unsigned n = status & 255;
        if ((status & 0xffffff00u)!=0x55430000u || n>partBytes) return -1;
        memcpy(out+total, parts[i].data, n);
        total += n;
        if (n<partBytes) break;
    }
    return (int)total;
}
#endif
