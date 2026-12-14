#include "group_read.h"
#include <assert.h>

int main(void)
{
    for (unsigned size=0; size<=groupBytes; ++size) {
        ReadPart parts[groupParts] = {0};
        unsigned char out[groupBytes+1] = {0};
        for (unsigned i=0; i<groupParts; ++i) {
            unsigned offset = i*partBytes;
            unsigned n = size-offset;
            if (n>partBytes) n=partBytes;
            parts[i].status = 0x55430000u+n;
            for (unsigned j=0; j<n; ++j) parts[i].data[j]=offset+j+1;
            if (n<partBytes) break;
        }
        assert(unpackGroup(out,parts)==(int)size);
        for (unsigned j=0; j<size; ++j) assert(out[j]==j+1);
        assert(!out[size]);
        if (size<groupBytes) {
            parts[size/partBytes].status = 0;
            assert(unpackGroup(out,parts)==-1);
            parts[size/partBytes].status = 0x55430019;
            assert(unpackGroup(out,parts)==-1);
        }
    }
}
