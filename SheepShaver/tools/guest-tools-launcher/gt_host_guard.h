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
 *
 * Shared contract: SheepStation-Apps vendors this file and guest_tools_common.h byte for
 * byte. After any edit, update shared-headers.json (hash, and version + 1).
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

/* 68k opcode of the host call (M68K_EMUL_OP_DEBUG_STR in src/include/emul_op.h). Only
 * SheepStation defines it: check gt_host_present() first, or real hardware takes an F-line trap. */
enum { kGtHostCallOpcode = 0xfe67 };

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

/*
 * Format "[SHEEPSTATION-SETTINGS]guest-tools-installed disc=<ver> cert=<0|1> tz=<0|1>"
 * into a bounded ASCII C string. Design precedent: `utmapp/UTM` (`SPICE vdagent`),
 * `insidegui/VirtualBuddy` (`GuestAdditionsDiskImage.swift`), `mihaip/infinite-mac`.
 */
static inline size_t gt_format_guest_tools_installed(char *buf,
                                                     size_t cap,
                                                     unsigned long disc_version,
                                                     unsigned char cert_installed,
                                                     unsigned char tz_installed)
{
    static const char kPrefix[] = "[SHEEPSTATION-SETTINGS]guest-tools-installed disc=";
    char digits[16];
    size_t nd = 0;
    size_t pos = 0;
    unsigned long ver = (disc_version > 65535UL) ? 65535UL : disc_version;
    size_t prefix_len = sizeof(kPrefix) - 1;

    if (buf == NULL || cap == 0) return 0;
    buf[0] = '\0';
    if (cap < prefix_len + 24) return 0;

    memcpy(buf, kPrefix, prefix_len);
    pos = prefix_len;

    if (ver == 0) {
        digits[nd++] = '0';
    } else {
        while (ver > 0 && nd < sizeof(digits)) {
            digits[nd++] = (char)('0' + (ver % 10UL));
            ver /= 10UL;
        }
    }
    while (nd > 0 && pos + 1 < cap) {
        buf[pos++] = digits[--nd];
    }
    if (pos + 13 >= cap) {
        buf[0] = '\0';
        return 0;
    }
    memcpy(buf + pos, " cert=", 6);
    pos += 6;
    buf[pos++] = cert_installed ? '1' : '0';
    memcpy(buf + pos, " tz=", 4);
    pos += 4;
    buf[pos++] = tz_installed ? '1' : '0';
    buf[pos] = '\0';
    return pos;
}

#endif /* GT_HOST_GUARD_H */
