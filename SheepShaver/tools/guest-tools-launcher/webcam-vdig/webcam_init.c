/*
 * "SheepStation Webcam" Classic Mac OS 9 System Extension ('INIT' 128).
 *
 * Minimal position-independent 68k INIT loader:
 * 1. Probes 0xFE7F (D0='NSCM', D1=0 -> 'NSOK') and stays dormant elsewhere.
 * 2. Verifies Code Fragment Manager (_CodeFragmentDispatch 0xAA5A) is active.
 * 3. Reads embedded PEF fragment 'NSWC' 128 into the System Heap and calls
 *    webcam_vdig_init_main() via GetMemFragment + NewRoutineDescriptor.
 */
#include <Multiverse.h>
#include <stdint.h>

enum {
    kWebcamMagic = 0x4E53434DUL,     /* 'NSCM' */
    kWebcamReplyOk = 0x4E534F4BUL,   /* 'NSOK' */
    kWebcamOpQuery = 0UL,
    kWebcamPefResType = 0x4E535743UL,/* 'NSWC' */
    kWebcamPefResID = 128,
    kTrapUnimplemented = 0xA89F
};

typedef void (*WebcamMainFn)(void);

static inline unsigned long call_webcam_query(void)
{
    register unsigned long d0 __asm__("d0") = kWebcamMagic;
    register unsigned long d1 __asm__("d1") = kWebcamOpQuery;
    __asm__ volatile(
        ".short 0xfe7f"
        : "+d"(d0)
        : "d"(d1)
        : "memory", "cc");
    return d0;
}

static inline void fill_frag_name(Str63 out)
{
    out[0] = 8;
    out[1] = 'S'; out[2] = 'S'; out[3] = 'W'; out[4] = 'e';
    out[5] = 'b'; out[6] = 'c'; out[7] = 'a'; out[8] = 'm';
    out[9] = '\0';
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

    if (*(const volatile uint32_t *)0x2860u != 0x53485354UL ||
        *(const volatile uint32_t *)0x2864u != 0x42616168UL) {
        return;
    }
    if (call_webcam_query() != kWebcamReplyOk) {
        return;
    }

    if (GetToolTrapAddress(_CodeFragmentDispatch & 0x03FF) ==
        GetToolTrapAddress(kTrapUnimplemented & 0x03FF)) {
        return;
    }

    h = Get1Resource((ResType)kWebcamPefResType, kWebcamPefResID);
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
                               (ProcInfoType)kCStackBased,
                               kPowerPCISA);
    if (upp == NULL) {
        CloseConnection(&conn);
        DisposePtr(pef);
        return;
    }
    ((WebcamMainFn)(void *)upp)();
    DisposeRoutineDescriptor(upp);
    /* pef stays allocated in the System Heap for the resident Component Manager entry point. */
}

__attribute__((section(".text.entry")))
void webcam_init_entry(void)
{
    /* The startup loader can supply a temporary heap. The fragment and its
     * Mixed Mode descriptors must survive after INIT returns, including when
     * Finder first draws its menu bar. Restore the caller's zone on every exit. */
    THz saved = GetZone();
    /* SysZone low-memory global, read explicitly like the host signature. */
    volatile uintptr_t sys_zone_addr = 0x02a6u;
    SetZone(*(THz *)sys_zone_addr);
    load_extension();
    SetZone(saved);
}
