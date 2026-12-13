/* Host fixture for the actual client entry points. Replace only low memory
 * and the Toolbox call so a missing guard becomes an observable invocation. */
#include <assert.h>
#include <stdint.h>
#include <string.h>
#define GUEST_TOOLS_COMMON_H
#define TARGET_CPU_PPC 1
typedef uint16_t UInt16;
typedef uint32_t UInt32;
typedef unsigned char Str255[256];
typedef void *UniversalProcPtr;
static UInt32 first, second, calls;
#define GT_READ_LOWMEM32(a) ((a) == kGtSheepStationSigAddr ? first : second)
#include "../../guest-tools-launcher/gt_host_guard.h"
static void CallUniversalProc(void *proc, int abi, Str255 msg, UInt32 regs[4])
{
    assert(proc && abi == 0x3f1 && msg[0] >= 13);
    ++calls;
    regs[0] = 0x55430000u;
}
#include "bridge.h"

int main(void)
{
    UInt32 regs[4];
    for (unsigned mask = 0; mask < 4; ++mask) {
        first = mask & 1 ? kGtSheepStationSig : 0;
        second = mask & 2 ? kGtSheepStationSig2 : 0;
        int valid = mask == 3;
        assert(terminalSession('T') == valid);
        assert(transfer(regs, NULL, 0) == (valid ? 0 : -1));
        assert(transfer(regs, "X", 1) == (valid ? 0 : -1));
        assert(terminalSession('X') == valid);
        assert(calls == (valid ? 4u : 0u));
    }
}
