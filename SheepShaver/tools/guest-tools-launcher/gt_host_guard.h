/*
 * Shared host-presence signature guard and string helpers for SheepStation Guest Tools.
 * Kept free of mac68k Toolbox structs so both Retro68 and host-side unit tests compile it.
 *
 * Design precedent: Bill Cavalieri (sheepforce 2df196c6c3, design only) gates
 * guest tools on a low-memory signature so real Macs, QEMU, DingusPPC, and
 * unpatched SheepShaver builds never receive an F-line opcode they treat as
 * dsLineFErr (error 10) or an unhandled DebugStr. On NewWorld Mac OS 9.2.2,
 * Apple's NanoKernel owns guest logical 0x2800 (instruction `b .+8`), so
 * SheepStation publishes 'SHST' at XLM_SHEEPSTATION_SIG (0x2860) and 'Baah'
 * at XLM_SHEEPSTATION_SIG2 (0x2864) in guest logical low memory.
 */
#ifndef GT_HOST_GUARD_H
#define GT_HOST_GUARD_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum {
    kGtSheepStationSigAddr = 0x2860u,
    kGtSheepStationSig = 0x53485354u,    /* 'SHST' */
    kGtSheepStationSig2Addr = 0x2864u,
    kGtSheepStationSig2 = 0x42616168u    /* 'Baah' */
};

#ifndef GT_READ_LOWMEM32
#define GT_READ_LOWMEM32(addr) (*(const volatile uint32_t *)(uintptr_t)(addr))
#endif

static inline unsigned char gt_host_present(void)
{
    return (GT_READ_LOWMEM32(kGtSheepStationSigAddr) == kGtSheepStationSig &&
            GT_READ_LOWMEM32(kGtSheepStationSig2Addr) == kGtSheepStationSig2) ? 1u : 0u;
}

static inline void gt_cstr_to_pstr(const char *cstr, unsigned char pstr[256])
{
    size_t len = 0;
    if (cstr != NULL) {
        len = strlen(cstr);
        if (len > 255) len = 255;
        memcpy(pstr + 1, cstr, len);
    }
    pstr[0] = (unsigned char)len;
}

#endif /* GT_HOST_GUARD_H */
