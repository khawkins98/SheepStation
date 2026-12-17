/*
 * PowerPC CFM fragment ('NSPT' 128) loaded at INIT time by "SheepStation Pointer".
 *
 * Clean-room Phase 2 Guest Tools CursorDeviceMoveTo direct pointer placement.
 * Behavioral/contract inspiration (Tier 2, zero code copied): Ptolemy v1.0-gold
 * (dadanobel/ptolemy, commit 0f2112f4686204bd01d5a381d0adaee706b013ab,
 * GPL-2.0-or-later):
 *   - guest/tools-classic/agent.c (agent_pointer, agent_init, L777-816):
 *     60 Hz Time Manager task obtaining _CursorDeviceDispatch (0xAADB),
 *     creating a CursorDevicePtr (CDM_NEW_DEVICE = 12), and placing the
 *     cursor via CursorDeviceMoveTo (CDM_MOVE_TO = 1)
 *   - src/devices.c & src/input.c: suppressing relative USB deltas while
 *     active and returning inactive when cursor is hidden or decoupled.
 *
 * Implemented independently over SheepStation's OP_DEBUG_STR (0xfe67)
 * "[SHEEPSTATION-POINTER]" bridge and low-memory host-presence guard (0x2860).
 * Executing CursorDeviceMoveTo inside the guest 60 Hz Time Manager task
 * avoids host Execute68k VM-on (Coherent/XLATE) re-entrancy hazards.
 */
#include <Multiverse.h>
#include <stdint.h>

typedef Ptr CursorDevicePtr;

enum {
    kSheepStationSigAddr = 0x2860u,
    kSheepStationSig = 0x53485354UL,  /* 'SHST' */
    kSheepStationSig2Addr = 0x2864u,
    kSheepStationSig2 = 0x42616168UL, /* 'Baah' */

    kPointerAckMagic = 0x50545231UL,  /* 'PTR1' */
    kPollPeriodMs = 16L,              /* ~60 Hz */

    kTrapCursorDeviceDispatch = 0xAADB,
    kTrapUnimplemented = 0xA89F,
    kCursorDeviceMoveTo = 1UL,
    kCursorDeviceNewDevice = 12UL,

    kPollProcInfo =
        kCStackBased |
        (kFourByteCode << 4) |
        (kFourByteCode << 6) |
        (kFourByteCode << 8),

    /* Mixed Mode ProcInfo for Time Manager task: kRegisterBased, void, A1 = TMTaskPtr. */
    kTimerProcInfo =
        kRegisterBased |
        ((kFourByteCode | (kRegisterA1 << 2)) << 11),

    /* Mixed Mode ProcInfo for _CursorDeviceDispatch (0xAADB):
     * kD0DispatchedPascalStackBased, 2-byte OSErr result, 4-byte selector in D0,
     * followed by 4-byte stack parameters. */
    kCursorNewDeviceProcInfo =
        kD0DispatchedPascalStackBased |
        (kTwoByteCode << 4) |
        STACK_ROUTINE_PARAMETER(1, kFourByteCode) |
        STACK_ROUTINE_PARAMETER(2, kFourByteCode),

    kCursorMoveToProcInfo =
        kD0DispatchedPascalStackBased |
        (kTwoByteCode << 4) |
        STACK_ROUTINE_PARAMETER(1, kFourByteCode) |
        STACK_ROUTINE_PARAMETER(2, kFourByteCode) |
        STACK_ROUTINE_PARAMETER(3, kFourByteCode) |
        STACK_ROUTINE_PARAMETER(4, kFourByteCode)
};

_Static_assert(TARGET_CPU_PPC && sizeof(void *) == 4 && sizeof(UInt32) == 4,
               "Mixed Mode 68k stub requires PPC32 CFM");
_Static_assert(kPollProcInfo == 0x000003f1,
               "kCStackBased | 4B D0 result | 4B pstr | 4B out_regs");
_Static_assert(kTimerProcInfo == 0x0000b802,
               "kRegisterBased | 4B A1 param");
_Static_assert(kCursorNewDeviceProcInfo == 0x000003e8,
               "kD0DispatchedPascalStackBased | 2B result | 4B D0 | 4B arg1");
_Static_assert(kCursorMoveToProcInfo == 0x00003fe8,
               "kD0DispatchedPascalStackBased | 2B result | 4B D0 | 3x 4B args");

static UInt16 kPointerPollStub[] = {
    0x2f02,         /* move.l d2,-(sp) */
    0x2f03,         /* move.l d3,-(sp) */
    0x2f2f, 0x000c, /* move.l 12(sp),-(sp)  -> pstr */
    0x42a7,         /* clr.l  -(sp)         -> dummy return slot */
    0x7000,         /* moveq  #0,d0 */
    0x7200,         /* moveq  #0,d1 */
    0x7400,         /* moveq  #0,d2 */
    0x7600,         /* moveq  #0,d3 */
    0xfe67,         /* M68K_EMUL_OP_DEBUG_STR */
    0x508f,         /* addq.l #8,sp */
    0x226f, 0x0010, /* movea.l 16(sp),a1    -> out_regs */
    0x22c0,         /* move.l d0,(a1)+ */
    0x22c1,         /* move.l d1,(a1)+ */
    0x22c2,         /* move.l d2,(a1)+ */
    0x22c3,         /* move.l d3,(a1)+ */
    0x261f,         /* move.l (sp)+,d3 */
    0x241f,         /* move.l (sp)+,d2 */
    0x4e75          /* rts */
};

static TMTask g_tm_task;
static UniversalProcPtr g_tm_upp = NULL;
static UniversalProcPtr g_cursor_dispatch_upp = NULL;
static CursorDevicePtr g_cursor_dev = NULL;
static Str63 g_poll_pstr;
static int32_t g_last_x = 0;
static int32_t g_last_y = 0;
static uint8_t g_has_last = 0;
static volatile uint8_t g_in_task = 0;

static void zero_bytes(void *ptr, uint32_t len)
{
    volatile uint8_t *p = (volatile uint8_t *)ptr;
    while (len-- > 0) {
        *p++ = 0;
    }
}

static uint32_t read_lowmem_u32(uint32_t addr)
{
    uint32_t v;
    __asm__ volatile("lwz %0, 0(%1)" : "=r"(v) : "b"(addr));
    return v;
}

static uint8_t host_present(void)
{
    return (read_lowmem_u32(kSheepStationSigAddr) == kSheepStationSig &&
            read_lowmem_u32(kSheepStationSig2Addr) == kSheepStationSig2) ? 1u : 0u;
}

static void init_poll_pstr(void)
{
    static const char kMsg[] = "[SHEEPSTATION-POINTER]";
    uint8_t i;
    uint8_t len = (uint8_t)(sizeof(kMsg) - 1u);
    g_poll_pstr[0] = len;
    for (i = 0; i < len; i++) {
        g_poll_pstr[1u + i] = (unsigned char)kMsg[i];
    }
    g_poll_pstr[1u + len] = '\0';
}

static void query_host_pointer(UInt32 out_regs[4])
{
    out_regs[0] = out_regs[1] = out_regs[2] = out_regs[3] = 0UL;
    (void)CallUniversalProc((UniversalProcPtr)(void *)kPointerPollStub,
                            (ProcInfoType)kPollProcInfo,
                            g_poll_pstr, out_regs);
}

static void poll_and_place_cursor(void)
{
    UInt32 regs[4];
    int32_t x;
    int32_t y;

    if (g_cursor_dispatch_upp == NULL || g_cursor_dev == NULL) {
        return;
    }

    query_host_pointer(regs);
    if (regs[3] != kPointerAckMagic || regs[0] == 0UL) {
        g_has_last = 0;
        return;
    }

    x = (int32_t)regs[1];
    y = (int32_t)regs[2];
    if (!g_has_last || x != g_last_x || y != g_last_y) {
        (void)CallUniversalProc(g_cursor_dispatch_upp,
                                (ProcInfoType)kCursorMoveToProcInfo,
                                (UInt32)kCursorDeviceMoveTo,
                                g_cursor_dev,
                                (long)x,
                                (long)y);
        g_last_x = x;
        g_last_y = y;
        g_has_last = 1;
    }
}

static void pointer_tm_task(TMTask *tm_task)
{
    if (tm_task == NULL) {
        return;
    }
    if (!g_in_task) {
        g_in_task = 1;
        poll_and_place_cursor();
        g_in_task = 0;
    }
    PrimeTime((QElemPtr)tm_task, kPollPeriodMs);
}

UInt32 pointer_patch_main(void)
{
    UniversalProcPtr trap_addr;
    UInt32 probe_regs[4];
    OSErr err;

    if (!host_present()) {
        return 0UL;
    }

    init_poll_pstr();
    MakeDataExecutable(kPointerPollStub, sizeof(kPointerPollStub));

    query_host_pointer(probe_regs);
    if (probe_regs[3] != kPointerAckMagic) {
        return 0UL;
    }

    trap_addr = (UniversalProcPtr)GetToolTrapAddress(kTrapCursorDeviceDispatch & 0x03FF);
    if (trap_addr == NULL ||
        trap_addr == (UniversalProcPtr)GetToolTrapAddress(kTrapUnimplemented & 0x03FF)) {
        return 0UL;
    }

    g_cursor_dev = NULL;
    err = (OSErr)CallUniversalProc(trap_addr,
                                   (ProcInfoType)kCursorNewDeviceProcInfo,
                                   (UInt32)kCursorDeviceNewDevice,
                                   &g_cursor_dev);
    if (err != noErr || g_cursor_dev == NULL) {
        g_cursor_dev = NULL;
        return 0UL;
    }

    g_tm_upp = NewRoutineDescriptor((ProcPtr)pointer_tm_task,
                                    (ProcInfoType)kTimerProcInfo,
                                    kPowerPCISA);
    if (g_tm_upp == NULL) {
        g_cursor_dev = NULL;
        return 0UL;
    }

    g_cursor_dispatch_upp = trap_addr;
    g_has_last = 0;
    g_in_task = 0;
    zero_bytes(&g_tm_task, sizeof(g_tm_task));
    g_tm_task.tmAddr = (ProcPtr)g_tm_upp;
    InsTime((QElemPtr)&g_tm_task);
    PrimeTime((QElemPtr)&g_tm_task, kPollPeriodMs);
    return 1UL;
}
