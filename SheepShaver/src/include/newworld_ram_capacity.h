/* Capacity policy is separate from the allocation model and live qualification. */
#ifndef NEWWORLD_RAM_CAPACITY_H
#define NEWWORLD_RAM_CAPACITY_H
#include <stdint.h>
#include <string.h>

// This is the closed engine-admission set, not the calculator's numeric domain.
// The 64/128 MiB producer topology was captured before NK entry on 2026-11-17;
// ordinary boot, memory integrity and lifecycle qualification are separate gates.
// Keep one list so allocation and execution policy cannot admit different sizes.
static inline bool NewWorldRamQualifiedCapacity(uint32_t size)
{
    return size == 0x04000000u || size == 0x08000000u ||
           size == 0x10000000u || size == 0x20000000u;
}
static inline bool NewWorldRamRequiresGuestPageMap(uint32_t size)
{
    // The historical 256 MiB alias and its fallback consumers stay unchanged.
    return NewWorldRamQualifiedCapacity(size) && size != 0x10000000u;
}
// Opt-in Coherent VM-on (#2871 Stage 4) RAM admission set. 256 MiB uses the
// default compatibility plan; 128 and 512 MiB use the guest-owned PageMap.
// Deliberately excludes 64 MiB until qualified separately under VM-on.
static inline bool NewWorldRamCoherentVmOnCapacity(uint32_t size)
{
    return size == 0x08000000u || size == 0x10000000u || size == 0x20000000u;
}
// A producer-only request remains a mandatory stop even at an admitted size.
// Keep its candidate domain separate: future observations must not silently
// become ordinary RAM admission merely by extending a diagnostic.
static inline bool NewWorldRamProducerCapacity(uint32_t size)
{
    return size == 0x04000000u || size == 0x08000000u ||
           size == 0x10000000u || size == 0x20000000u;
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
