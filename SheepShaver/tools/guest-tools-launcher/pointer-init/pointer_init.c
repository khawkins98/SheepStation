/*
 * "SheepStation Pointer" Classic Mac OS 9 System Extension ('INIT' 128).
 *
 * Clean-room Phase 2 Guest Tools direct pointer placement loader.
 * Behavioral/contract inspiration (Tier 2, zero code copied): Ptolemy v1.0-gold
 * (dadanobel/ptolemy, commit 0f2112f4686204bd01d5a381d0adaee706b013ab,
 * GPL-2.0-or-later):
 *   - guest/tools-classic/agent.c (agent_init, agent_pointer, L777-816):
 *     60 Hz Time Manager task driving CursorDeviceMoveTo
 *   - src/devices.c & src/input.c: host-cursor placement coordination.
 *
 * Minimal position-independent 68k INIT loader:
 * 1. Verifies SheepStation's low-memory host-presence signature ('SHST'/'Baah'
 *    at 0x2860/0x2864, matching gt_host_guard.h) and stays dormant elsewhere.
 * 2. Verifies Code Fragment Manager (_CodeFragmentDispatch 0xAA5A) and Cursor
 *    Device Manager (_CursorDeviceDispatch 0xAADB) are implemented.
 * 3. Loads embedded PEF fragment 'NSPT' 128 into the System Heap and calls
 *    pointer_patch_main() via GetMemFragment + NewRoutineDescriptor.
 */
#include <Multiverse.h>
#include <stdint.h>

enum {
    kPointerPefResType = 0x4E535054UL, /* 'NSPT' */
    kPointerPefResID = 128,
    kTrapCursorDeviceDispatch = 0xAADB,
    kTrapUnimplemented = 0xA89F,
    kPatchMainProcInfo = kCStackBased | (kFourByteCode << kCallingConventionWidth)
};

typedef UInt32 (*PointerMainFn)(void);

static inline void fill_frag_name(Str63 out)
{
    out[0] = 9;
    out[1] = 'S'; out[2] = 'S'; out[3] = 'P'; out[4] = 'o';
    out[5] = 'i'; out[6] = 'n'; out[7] = 't'; out[8] = 'e';
    out[9] = 'r'; out[10] = '\0';
}

static void load_extension(void)
{
    Handle h;
    Size sz;
    Ptr pef;
    ConnectionID conn = NULL;
    Ptr main_addr = NULL;
    Str63 frag_name;
    Str255 err_name;
    UniversalProcPtr upp;
    UInt32 installed;

    if (*(const volatile uint32_t *)0x2860u != 0x53485354UL ||
        *(const volatile uint32_t *)0x2864u != 0x42616168UL) {
        return;
    }

    if (GetToolTrapAddress(_CodeFragmentDispatch & 0x03FF) ==
        GetToolTrapAddress(kTrapUnimplemented & 0x03FF)) {
        return;
    }
    if (GetToolTrapAddress(kTrapCursorDeviceDispatch & 0x03FF) ==
        GetToolTrapAddress(kTrapUnimplemented & 0x03FF)) {
        return;
    }

    h = Get1Resource((ResType)kPointerPefResType, kPointerPefResID);
    if (h == NULL || *h == NULL) {
        return;
    }
    sz = GetHandleSize(h);
    if (sz <= 0) {
        ReleaseResource(h);
        return;
    }
    pef = NewPtrSys(sz);
    if (pef == NULL) {
        ReleaseResource(h);
        return;
    }
    BlockMoveData(*h, pef, sz);
    ReleaseResource(h);

    fill_frag_name(frag_name);
    err_name[0] = 0;
    if (GetMemFragment(pef, (uint32_t)sz, frag_name, kReferenceCFrag,
                       &conn, &main_addr, err_name) != noErr ||
        main_addr == NULL) {
        DisposePtr(pef);
        return;
    }

    upp = NewRoutineDescriptor((ProcPtr)main_addr,
                               (ProcInfoType)kPatchMainProcInfo,
                               kPowerPCISA);
    if (upp == NULL) {
        CloseConnection(&conn);
        DisposePtr(pef);
        return;
    }
    installed = ((PointerMainFn)(void *)upp)();
    DisposeRoutineDescriptor(upp);
    if (installed == 0UL) {
        CloseConnection(&conn);
        DisposePtr(pef);
        return;
    }
    /* pef stays allocated in the System Heap for the resident Time Manager task. */
}

__attribute__((section(".text.entry")))
void pointer_init_entry(void)
{
    /* The startup loader can supply a temporary heap. The fragment and its
     * Mixed Mode descriptors must survive after INIT returns. */
    THz saved = GetZone();
    volatile uintptr_t sys_zone_addr = 0x02a6u;
    SetZone(*(THz *)sys_zone_addr);
    load_extension();
    SetZone(saved);
}
