/* Capacity policy is separate from the allocation model and live qualification. */
/*
 * Mac OS 9.2.2 >512 MB RAM capacity qualification (768 / 1024 MB).
 * Behavioral oracle only (zero code imported): Ptolemy v1.0-gold
 * (dadanobel/ptolemy, commit 0f2112f4686204bd01d5a381d0adaee706b013ab,
 * product/InstallCore.swift:1190-1195) confirms retail Mac OS 9.2.2 runs up to
 * 1024+ MB and disables guest Virtual Memory automatically at >= 1 GB. Bank
 * topology and layout admission here remain independently captured from
 * SheepStation's v02.28 ROM.
 */
#ifndef NEWWORLD_RAM_CAPACITY_H
#define NEWWORLD_RAM_CAPACITY_H
#include <stdint.h>
#include <string.h>

// Parse the integer `ramsize` pref: bare integers below 4096 are MiB counts
// (fixing the historical <= 1000 threshold that treated `ramsize 1024` as
// 1024 bytes and silently clamped it to 16 MiB), clamping values < 16 MiB.
static inline uint32_t SheepShaverParseRamSizePref(int32_t raw_size, bool *clamped_to_min = NULL)
{
    uint32_t size = raw_size > 0 ? (uint32_t)raw_size : 0u;
    if (size < 4096u) {
        size *= 1024u * 1024u;
    }
    if (size < 16u * 1024u * 1024u) {
        if (clamped_to_min) *clamped_to_min = true;
        return 16u * 1024u * 1024u;
    }
    if (clamped_to_min) *clamped_to_min = false;
    return size;
}

// This is the closed engine-admission set, not the calculator's numeric domain.
// The 64/128 MiB producer topology was captured before NK entry on 2026-11-17;
// ordinary boot, memory integrity and lifecycle qualification are separate gates.
// Keep one list so allocation and execution policy cannot admit different sizes.
static inline bool NewWorldRamQualifiedCapacity(uint32_t size)
{
    return size == 0x04000000u || size == 0x08000000u ||
           size == 0x10000000u || size == 0x20000000u ||
           size == 0x30000000u || size == 0x40000000u;
}
static inline bool NewWorldRamRequiresGuestPageMap(uint32_t size)
{
    // The historical 256 MiB alias and its fallback consumers stay unchanged.
    return NewWorldRamQualifiedCapacity(size) && size != 0x10000000u;
}
// Opt-in Coherent VM-on (#2871 Stage 4) RAM admission set. 256 MiB uses the
// default compatibility plan; 128, 512 and 768 MiB use the guest-owned PageMap.
// Excludes 64 MiB (until qualified under VM-on) and 1024 MiB (retail Mac OS 9
// disables Virtual Memory at >= 1 GB, so Follow Mac OS stays on hybrid VM-off).
static inline bool NewWorldRamCoherentVmOnCapacity(uint32_t size)
{
    return size == 0x08000000u || size == 0x10000000u ||
           size == 0x20000000u || size == 0x30000000u;
}
// A producer-only request remains a mandatory stop even at an admitted size.
// Keep its candidate domain separate: future observations must not silently
// become ordinary RAM admission merely by extending a diagnostic.
static inline bool NewWorldRamProducerCapacity(uint32_t size)
{
    return size == 0x04000000u || size == 0x08000000u ||
           size == 0x10000000u || size == 0x20000000u ||
           size == 0x30000000u || size == 0x40000000u;
}
static inline bool NewWorldRamGuestPageMapCapacity(uint32_t size, bool producer_only)
{
    return NewWorldRamRequiresGuestPageMap(size) ||
           (producer_only && NewWorldRamProducerCapacity(size));
}
// Historical PMDT and packed-alias experiments are not part of the guest-owned
// PageMap contract. An explicit experiment must not alter a qualified layout.
static inline bool NewWorldRamLegacyExperimentsOffFor(const char *pmdt, const char *alias)
{
    return (!pmdt || strcmp(pmdt, "1") != 0) && (!alias || strcmp(alias, "1") != 0);
}
// Match the two allocator readers exactly: claim-base honors every nonempty
// value; top-down treats every nonempty value other than literal "0" as on.
// A captured default topology cannot establish any of those alternate layouts.
static inline bool NewWorldRamDefaultClaimPolicyFor(const char *base, const char *topdown)
{
    return (!base || !*base) && (!topdown || !*topdown || strcmp(topdown, "0") == 0);
}
#endif
