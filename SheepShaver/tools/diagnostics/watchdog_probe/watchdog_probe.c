/*
 * WatchdogProbe - Spike 2 (G93-4) diagnostic guest application for Mac OS 9.2.2.
 *
 * Exercises cleanly separated guest states for host watchdog observation:
 *   1: Serial cooperative compute (cancel via Esc or Cmd-.)
 *   2: Preemptive MPCreateTask compute + heartbeat (cancel via Esc or Cmd-.)
 *   3: Healthy compute with NO WaitNextEvent (5 s missing event-loop heartbeat)
 *   4: Blocking Alert modal dialog (modal=1, dismiss with Return/OK)
 *   5: Synchronous Toolbox Delay(480) (8 s mid-Toolbox wait)
 *   6: Pure PPC tight spin with MSR[EE]=1 (6 s)
 *   7: Pure PPC tight spin with MSR[EE]=0 via EnterSupervisorMode + mtmsr (13 s)
 *   8: Bounded 68k DR tight loop via CallUniversalProc(kM68kISA) (~6 s)
 *   9: Unbounded 68k DR infinite loop (0x60fe BRA.S *) for final blind-spot test
 *   Q / Cmd-Q: Clean Quit
 */

#include <Multiverse.h>

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum {
    kPowerPCCFragArch = 0x70777063u, /* 'pwpc' */
    kDurationImmediate = 0,
    kDurationForever = 0x7fffffff,
    kMpCancelledStatus = -2000,
    kMpCompletedStatus = 0,
    kSerialWorkSteps = 400,
    kMpWorkUnits = 1000000u,
    kAppleMenuID = 128,
    kFileMenuID = 129,
    kQuitItem = 1,
    kCancelItem = 2,
    kModalAlertID = 128,
    k68kProcInfo = kCStackBased | (kFourByteCode << 4)
};

typedef SInt32 OSStatus;
typedef UInt32 ItemCount;
typedef UInt32 ByteCount;
typedef UInt32 OptionBits;
typedef struct OpaqueMPTaskID *MPTaskID;
typedef struct OpaqueMPQueueID *MPQueueID;
typedef OSStatus (*MpTaskProc)(void *parameter);

typedef Boolean (*FnMPIsFullyInitialized)(void);
typedef ItemCount (*FnMPProcessors)(void);
typedef OSStatus (*FnMPCreateTask)(MpTaskProc, void *, ByteCount, MPQueueID, void *, void *, OptionBits, MPTaskID *);
typedef void (*FnMPExit)(OSStatus);
typedef OSStatus (*FnMPCreateQueue)(MPQueueID *);
typedef OSStatus (*FnMPDeleteQueue)(MPQueueID);
typedef OSStatus (*FnMPNotifyQueue)(MPQueueID, void *, void *, void *);
typedef OSStatus (*FnMPWaitOnQueue)(MPQueueID, void **, void **, void **, SInt32);
typedef SInt32 (*FnIncrementAtomic)(SInt32 *value);
typedef void (*FnSynchronizeIO)(void);

extern void EnterSupervisorMode(void);

static struct {
    Boolean mp_ok;
    FnMPIsFullyInitialized MPIsFullyInitialized;
    FnMPProcessors MPProcessors;
    FnMPCreateTask MPCreateTask;
    FnMPExit MPExit;
    FnMPCreateQueue MPCreateQueue;
    FnMPDeleteQueue MPDeleteQueue;
    FnMPNotifyQueue MPNotifyQueue;
    FnMPWaitOnQueue MPWaitOnQueue;
    Boolean ds_ok;
    FnIncrementAtomic IncrementAtomic;
    FnSynchronizeIO SynchronizeIO;
} g_api;

static WindowPtr g_win = NULL;
static Boolean g_running = true;
static char g_status[160] = "Idle: press 1..9 (Esc/Cmd-. cancel, Cmd-Q quit)";

static short g_log_ref = 0;
static short g_log_vref = 0;
static Boolean g_log_open = false;

static Boolean g_serial_active = false;
static unsigned g_serial_step = 0;
static unsigned g_serial_cancels = 0;
static unsigned g_serial_completes = 0;
static Ptr g_serial_buf = NULL;
static volatile uint32_t g_sink_accum = 0;

static Boolean g_mp_active = false;
static MPQueueID g_mp_queue = NULL;
static MPTaskID g_mp_task = NULL;
static volatile uint32_t g_mp_stop = 0;
static volatile uint32_t g_mp_progress = 0;
static unsigned g_mp_cancels = 0;
static unsigned g_mp_completes = 0;

static MPQueueID g_hb_queue = NULL;
static MPQueueID g_hb_sleep_queue = NULL;
static MPTaskID g_hb_task = NULL;
static volatile uint32_t g_hb_stop = 0;
static volatile uint32_t g_hb_count = 0;

static UInt32 g_initial_freemem = 0;

static void cstr_to_pstr(const char *s, Str255 out)
{
    size_t n = strlen(s);
    if (n > 255) n = 255;
    out[0] = (unsigned char)n;
    if (n > 0) memcpy(out + 1, s, n);
}

static Boolean find_volume(const char *name, short *out_vref)
{
    HParamBlockRec pb;
    Str63 vname;
    short idx;
    size_t tlen = strlen(name);
    for (idx = 1; idx <= 32; ++idx) {
        memset(&pb, 0, sizeof pb);
        memset(vname, 0, sizeof vname);
        pb.volumeParam.ioNamePtr = vname;
        pb.volumeParam.ioVolIndex = idx;
        if (PBHGetVInfoSync(&pb) != noErr) break;
        if ((size_t)vname[0] == tlen && memcmp(vname + 1, name, tlen) == 0) {
            *out_vref = pb.volumeParam.ioVRefNum;
            return true;
        }
    }
    return false;
}

static void log_open(void)
{
    FSSpec spec;
    short vref = 0;
    OSErr err;
    Str255 pname;
    cstr_to_pstr("watchdog_probe.txt", pname);
    if (find_volume("TestOut", &vref)) {
        err = FSMakeFSSpec(vref, 2L, pname, &spec);
    } else {
        ProcessSerialNumber psn = {0, kCurrentProcess};
        ProcessInfoRec info;
        FSSpec app_spec;
        memset(&info, 0, sizeof info);
        info.processInfoLength = sizeof info;
        info.processAppSpec = &app_spec;
        if (GetProcessInformation(&psn, &info) != noErr) return;
        err = FSMakeFSSpec(app_spec.vRefNum, app_spec.parID, pname, &spec);
    }
    if (err != noErr && err != fnfErr) return;
    err = FSpCreate(&spec, 'WDGP', 'TEXT', smSystemScript);
    if (err != noErr && err != dupFNErr) return;
    if (FSpOpenDF(&spec, fsRdWrPerm, &g_log_ref) != noErr) return;
    (void)SetEOF(g_log_ref, 0);
    g_log_vref = spec.vRefNum;
    g_log_open = true;
}

static void log_line(const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    int n;
    LONGINT cnt;
    if (!g_log_open) return;
    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof buf - 2, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((size_t)n > sizeof buf - 2) n = (int)(sizeof buf - 2);
    buf[n++] = '\n';
    buf[n] = '\0';
    cnt = (LONGINT)n;
    (void)FSWrite(g_log_ref, &cnt, buf);
    (void)FlushVol(NULL, g_log_vref);
}

static void log_close(void)
{
    if (!g_log_open) return;
    (void)FlushVol(NULL, g_log_vref);
    (void)FSClose(g_log_ref);
    g_log_open = false;
}

static Boolean lookup_sym(ConnectionID conn, const char *name, void **fn_out)
{
    Str255 pname;
    Ptr sym = NULL;
    SymClass cls = 0;
    cstr_to_pstr(name, pname);
    if (FindSymbol(conn, pname, &sym, &cls) != noErr || sym == NULL) return false;
    *fn_out = (void *)sym;
    return true;
}

static void resolve_apis(void)
{
    ConnectionID conn = NULL;
    Ptr main_addr = NULL;
    Str255 err_name;

    Str255 mp_name, ds_name;
    cstr_to_pstr("MPLibrary", mp_name);
    cstr_to_pstr("DriverServicesLib", ds_name);

    if (GetSharedLibrary(mp_name, kPowerPCCFragArch, kReferenceCFrag,
                         &conn, &main_addr, err_name) == noErr) {
        g_api.mp_ok =
            lookup_sym(conn, "_MPIsFullyInitialized", (void **)&g_api.MPIsFullyInitialized) &&
            lookup_sym(conn, "MPProcessors", (void **)&g_api.MPProcessors) &&
            lookup_sym(conn, "MPCreateTask", (void **)&g_api.MPCreateTask) &&
            lookup_sym(conn, "MPExit", (void **)&g_api.MPExit) &&
            lookup_sym(conn, "MPCreateQueue", (void **)&g_api.MPCreateQueue) &&
            lookup_sym(conn, "MPDeleteQueue", (void **)&g_api.MPDeleteQueue) &&
            lookup_sym(conn, "MPNotifyQueue", (void **)&g_api.MPNotifyQueue) &&
            lookup_sym(conn, "MPWaitOnQueue", (void **)&g_api.MPWaitOnQueue) &&
            g_api.MPIsFullyInitialized();
    }
    if (GetSharedLibrary(ds_name, kPowerPCCFragArch, kReferenceCFrag,
                         &conn, &main_addr, err_name) == noErr) {
        g_api.ds_ok =
            lookup_sym(conn, "IncrementAtomic", (void **)&g_api.IncrementAtomic) &&
            lookup_sym(conn, "SynchronizeIO", (void **)&g_api.SynchronizeIO);
    }
}

__attribute__((noinline))
static uint64_t read_tb(void)
{
    uint32_t hi1, lo, hi2;
    do {
        __asm__ volatile("mftbu %0" : "=r"(hi1));
        __asm__ volatile("mftb %0" : "=r"(lo));
        __asm__ volatile("mftbu %0" : "=r"(hi2));
    } while (hi1 != hi2);
    return (((uint64_t)hi1) << 32) | lo;
}

__attribute__((noinline))
static uint32_t tb_per_sec(void)
{
    /* NewWorld PowerPC timebase ~25 MHz (approximate for bounded probe waits). */
    return 25000000u;
}

static void set_status(const char *msg)
{
    snprintf(g_status, sizeof g_status, "%s", msg);
    if (g_win != NULL) {
        SetPort(g_win);
        InvalRect(&g_win->portRect);
    }
}

static void draw_window(void)
{
    Rect r;
    char line[180];
    Str255 pstr;
    if (g_win == NULL) return;
    SetPort(g_win);
    EraseRect(&g_win->portRect);
    TextFont(0);
    TextSize(12);

    MoveTo(16, 28);
    cstr_to_pstr("WatchdogProbe (Spike 2 / G93-4)", pstr);
    DrawString(pstr);

    MoveTo(16, 54);
    cstr_to_pstr(g_status, pstr);
    DrawString(pstr);

    snprintf(line, sizeof line, "Serial: active=%d step=%u/%u ok=%u cancel=%u",
             (int)g_serial_active, g_serial_step, (unsigned)kSerialWorkSteps,
             g_serial_completes, g_serial_cancels);
    MoveTo(16, 86);
    cstr_to_pstr(line, pstr);
    DrawString(pstr);

    snprintf(line, sizeof line, "MP: ok=%d active=%d prog=%lu ok=%u cancel=%u hb=%lu",
             (int)g_api.mp_ok, (int)g_mp_active, (unsigned long)g_mp_progress,
             g_mp_completes, g_mp_cancels, (unsigned long)g_hb_count);
    MoveTo(16, 108);
    cstr_to_pstr(line, pstr);
    DrawString(pstr);

    snprintf(line, sizeof line, "FreeMem: init=%lu now=%lu ticks=%lu",
             (unsigned long)g_initial_freemem, (unsigned long)FreeMem(),
             (unsigned long)TickCount());
    MoveTo(16, 130);
    cstr_to_pstr(line, pstr);
    DrawString(pstr);

    MoveTo(16, 166);
    cstr_to_pstr("Keys: 1=Serial 2=MP 3=NoWNE(5s) 4=Modal 5=Delay(8s)", pstr);
    DrawString(pstr);
    MoveTo(16, 188);
    cstr_to_pstr("      6=PPC_EE1(6s) 7=PPC_EE0(13s) 8=68k_Bounded 9=68k_Inf", pstr);
    DrawString(pstr);
    MoveTo(16, 210);
    cstr_to_pstr("      Esc / Cmd-. = Cancel active job | Cmd-Q = Quit", pstr);
    DrawString(pstr);

    SetRect(&r, 12, 38, 540, 224);
    FrameRect(&r);
}

static OSStatus mp_heartbeat_worker(void *param)
{
    void *p1 = NULL, *p2 = NULL, *p3 = NULL;
    (void)param;
    while (!g_hb_stop) {
        if (g_hb_sleep_queue != NULL) {
            /* Block cleanly for 100 ms without spinning single-CPU Blue time. */
            (void)g_api.MPWaitOnQueue(g_hb_sleep_queue, &p1, &p2, &p3, 100);
        }
        g_hb_count = g_hb_count + 1u;
    }
    if (g_hb_queue != NULL) {
        (void)g_api.MPNotifyQueue(g_hb_queue, (void *)1, NULL, NULL);
    }
    return 0;
}

static void start_heartbeat_task(void)
{
    if (!g_api.mp_ok) return;
    if (g_api.MPCreateQueue(&g_hb_queue) != noErr || g_hb_queue == NULL) return;
    if (g_api.MPCreateQueue(&g_hb_sleep_queue) != noErr || g_hb_sleep_queue == NULL) {
        (void)g_api.MPDeleteQueue(g_hb_queue);
        g_hb_queue = NULL;
        return;
    }
    g_hb_stop = 0;
    if (g_api.MPCreateTask(mp_heartbeat_worker, NULL, 32 * 1024,
                           NULL, NULL, NULL, 0, &g_hb_task) != noErr) {
        (void)g_api.MPDeleteQueue(g_hb_sleep_queue);
        (void)g_api.MPDeleteQueue(g_hb_queue);
        g_hb_sleep_queue = NULL;
        g_hb_queue = NULL;
    }
}

static void stop_heartbeat_task(void)
{
    void *p1 = NULL, *p2 = NULL, *p3 = NULL;
    if (!g_api.mp_ok || g_hb_queue == NULL) return;
    g_hb_stop = 1;
    if (g_hb_sleep_queue != NULL) {
        (void)g_api.MPNotifyQueue(g_hb_sleep_queue, (void *)1, NULL, NULL);
    }
    (void)g_api.MPWaitOnQueue(g_hb_queue, &p1, &p2, &p3, kDurationForever);
    if (g_hb_sleep_queue != NULL) {
        (void)g_api.MPDeleteQueue(g_hb_sleep_queue);
        g_hb_sleep_queue = NULL;
    }
    (void)g_api.MPDeleteQueue(g_hb_queue);
    g_hb_queue = NULL;
    g_hb_task = NULL;
}

__attribute__((noinline))
static uint32_t burn_ppc_slice(uint64_t ticks_delta, uint32_t seed)
{
    uint64_t deadline = read_tb() + ticks_delta;
    uint32_t acc = seed;
    while (read_tb() < deadline) {
        acc = (acc * 1664525u) + 1013904223u;
    }
    return acc;
}

static void serial_start(void)
{
    if (g_serial_active || g_mp_active) return;
    g_serial_buf = NewPtr(64 * 1024);
    g_serial_active = true;
    g_serial_step = 0;
    set_status("Serial compute active (Esc/Cmd-. to cancel)");
    log_line("SERIAL_START step=0 freemem=%lu ticks=%lu",
             (unsigned long)FreeMem(), (unsigned long)TickCount());
}

static void serial_step_once(void)
{
    if (!g_serial_active) return;
    /* ~35 ms per cooperative chunk -> ~14 s total if uncancelled. */
    g_sink_accum ^= burn_ppc_slice((uint64_t)(tb_per_sec() / 28u), g_serial_step);
    ++g_serial_step;
    if (g_serial_step >= kSerialWorkSteps) {
        if (g_serial_buf != NULL) {
            DisposePtr(g_serial_buf);
            g_serial_buf = NULL;
        }
        g_serial_active = false;
        ++g_serial_completes;
        set_status("Serial compute completed");
        log_line("SERIAL_COMPLETE ok=%u freemem=%lu ticks=%lu",
                 g_serial_completes, (unsigned long)FreeMem(), (unsigned long)TickCount());
    }
}

static void serial_cancel(void)
{
    if (!g_serial_active) return;
    if (g_serial_buf != NULL) {
        DisposePtr(g_serial_buf);
        g_serial_buf = NULL;
    }
    g_serial_active = false;
    ++g_serial_cancels;
    set_status("Serial compute cancelled cleanly");
    log_line("SERIAL_CANCELLED step=%u cancels=%u freemem=%lu ticks=%lu",
             g_serial_step, g_serial_cancels, (unsigned long)FreeMem(), (unsigned long)TickCount());
}

__attribute__((noinline))
static OSStatus mp_compute_worker(void *param)
{
    uint32_t i;
    uint32_t acc = 0x12345678u;
    (void)param;
    for (i = 0; i < kMpWorkUnits; ++i) {
        if (g_mp_stop) {
            g_sink_accum ^= acc;
            if (g_mp_queue != NULL) {
                (void)g_api.MPNotifyQueue(g_mp_queue, (void *)(uintptr_t)kMpCancelledStatus,
                                          (void *)(uintptr_t)i, NULL);
            }
            return kMpCancelledStatus;
        }
        acc ^= burn_ppc_slice((uint64_t)(tb_per_sec() / 100u), i);
        g_mp_progress = i + 1u;
    }
    g_sink_accum ^= acc;
    if (g_mp_queue != NULL) {
        (void)g_api.MPNotifyQueue(g_mp_queue, (void *)(uintptr_t)kMpCompletedStatus,
                                  (void *)(uintptr_t)kMpWorkUnits, NULL);
    }
    return kMpCompletedStatus;
}

static void mp_start(void)
{
    if (!g_api.mp_ok || g_serial_active || g_mp_active) return;
    if (g_api.MPCreateQueue(&g_mp_queue) != noErr || g_mp_queue == NULL) {
        log_line("MP_START_ERR queue");
        return;
    }
    g_mp_stop = 0;
    g_mp_progress = 0;
    if (g_api.MPCreateTask(mp_compute_worker, NULL, 64 * 1024,
                           NULL, NULL, NULL, 0, &g_mp_task) != noErr) {
        (void)g_api.MPDeleteQueue(g_mp_queue);
        g_mp_queue = NULL;
        log_line("MP_START_ERR task");
        return;
    }
    g_mp_active = true;
    set_status("MP task compute active (Esc/Cmd-. to cancel)");
    log_line("MP_START freemem=%lu ticks=%lu",
             (unsigned long)FreeMem(), (unsigned long)TickCount());
}

static void mp_poll_completion(Boolean wait_forever)
{
    void *p1 = NULL, *p2 = NULL, *p3 = NULL;
    OSStatus err;
    if (!g_mp_active || g_mp_queue == NULL) return;
    err = g_api.MPWaitOnQueue(g_mp_queue, &p1, &p2, &p3,
                              wait_forever ? kDurationForever : kDurationImmediate);
    if (err != noErr) return;
    (void)g_api.MPDeleteQueue(g_mp_queue);
    g_mp_queue = NULL;
    g_mp_task = NULL;
    g_mp_active = false;
    if ((int32_t)(intptr_t)p1 == kMpCancelledStatus) {
        ++g_mp_cancels;
        set_status("MP task cancelled cleanly");
        log_line("MP_CANCELLED units=%lu cancels=%u freemem=%lu ticks=%lu",
                 (unsigned long)(uintptr_t)p2, g_mp_cancels,
                 (unsigned long)FreeMem(), (unsigned long)TickCount());
    } else {
        ++g_mp_completes;
        set_status("MP task completed");
        log_line("MP_COMPLETE ok=%u freemem=%lu ticks=%lu",
                 g_mp_completes, (unsigned long)FreeMem(), (unsigned long)TickCount());
    }
}

static void mp_cancel(void)
{
    if (!g_mp_active) return;
    g_mp_stop = 1;
    mp_poll_completion(true);
}

__attribute__((noinline))
static void watchdog_healthy_no_wne_compute(unsigned seconds)
{
    uint64_t end_tb = read_tb() + (uint64_t)seconds * tb_per_sec();
    uint32_t acc = 0xCAFEBABEu;
    while (read_tb() < end_tb) {
        acc = (acc * 1103515245u) + 12345u;
    }
    g_sink_accum ^= acc;
}

__attribute__((noinline))
static void watchdog_modal_dialog(void)
{
    short item;
    set_status("Modal dialog open...");
    log_line("MODAL_BEGIN ticks=%lu", (unsigned long)TickCount());
    item = Alert(kModalAlertID, NULL);
    set_status("Modal dialog dismissed");
    log_line("MODAL_END item=%d ticks=%lu", (int)item, (unsigned long)TickCount());
}

__attribute__((noinline))
static void watchdog_mid_toolbox_delay(unsigned ticks_to_wait)
{
    LONGINT final_ticks = 0;
    set_status("Mid-Toolbox Delay active...");
    log_line("TOOLBOX_DELAY_BEGIN ticks=%lu", (unsigned long)TickCount());
    Delay((LONGINT)ticks_to_wait, &final_ticks);
    set_status("Mid-Toolbox Delay complete");
    log_line("TOOLBOX_DELAY_END final=%ld ticks=%lu",
             (long)final_ticks, (unsigned long)TickCount());
}

__attribute__((noinline))
static void watchdog_ppc_spin_ee_on(unsigned seconds)
{
    uint64_t end_tb = read_tb() + (uint64_t)seconds * tb_per_sec();
    uint32_t acc = 1u;
    set_status("PPC spin EE=1 active...");
    log_line("PPC_SPIN_EE1_BEGIN ticks=%lu", (unsigned long)TickCount());
    while (read_tb() < end_tb) {
        acc += 3u;
    }
    g_sink_accum ^= acc;
    set_status("PPC spin EE=1 finished");
    log_line("PPC_SPIN_EE1_END ticks=%lu", (unsigned long)TickCount());
}

__attribute__((noinline))
static void watchdog_ppc_spin_msr_ee_off(unsigned seconds)
{
    uint32_t orig_msr = 0;
    uint32_t masked_msr = 0;
    uint64_t end_tb;
    uint32_t acc = 1u;
    set_status("PPC spin EE=0 active...");
    log_line("PPC_SPIN_EE0_BEGIN ticks=%lu", (unsigned long)TickCount());

    EnterSupervisorMode();
    __asm__ volatile("mfmsr %0" : "=r"(orig_msr));
    masked_msr = orig_msr & ~0x8000u;
    __asm__ volatile("mtmsr %0; isync" : : "r"(masked_msr) : "memory");

    end_tb = read_tb() + (uint64_t)seconds * tb_per_sec();
    while (read_tb() < end_tb) {
        acc += 7u;
    }
    g_sink_accum ^= acc;

    __asm__ volatile("mtmsr %0; isync" : : "r"(orig_msr | 0x8000u) : "memory");
    set_status("PPC spin EE=0 recovered");
    log_line("PPC_SPIN_EE0_END orig_msr=0x%08lx masked=0x%08lx ticks=%lu",
             (unsigned long)orig_msr, (unsigned long)masked_msr, (unsigned long)TickCount());
}

__attribute__((noinline))
static void watchdog_68k_dr_spin(Boolean infinite)
{
    /*
     * Bounded 68k loop (~3-4s at ~250M JIT 68k iter/s):
     *   0x00: 223c 0000 001a   move.l #26, d1
     *   0x06: 203c 0200 0000   move.l #0x02000000, d0
     *   0x0c: 5380             subq.l #1, d0
     *   0x0e: 66fc             bne.s  -4  (-> 0x0c)
     *   0x10: 5381             subq.l #1, d1
     *   0x12: 66f2             bne.s  -14 (-> 0x06)
     *   0x14: 7000             moveq  #0, d0
     *   0x16: 4e75             rts
     *
     * Unbounded 68k loop:
     *   60fe             bra.s  *
     */
    static UInt16 kBounded68k[] = {
        0x223c, 0x0000, 0x001a,
        0x203c, 0x0200, 0x0000,
        0x5380,
        0x66fc,
        0x5381,
        0x66f2,
        0x7000,
        0x4e75
    };
    static UInt16 kInfinite68k[] = {
        0x60fe
    };
    UInt16 *code = infinite ? kInfinite68k : kBounded68k;
    Size sz = infinite ? sizeof kInfinite68k : sizeof kBounded68k;
    UniversalProcPtr upp;

    set_status(infinite ? "68k DR infinite spin..." : "68k DR bounded spin...");
    log_line("DR_SPIN_BEGIN infinite=%d ticks=%lu",
             (int)infinite, (unsigned long)TickCount());
    MakeDataExecutable(code, sz);
    upp = NewRoutineDescriptor((ProcPtr)code, k68kProcInfo, kM68kISA);
    if (upp != NULL) {
        (void)CallUniversalProc(upp, k68kProcInfo);
        DisposeRoutineDescriptor(upp);
    }
    set_status("68k DR spin returned");
    log_line("DR_SPIN_END ticks=%lu", (unsigned long)TickCount());
}

static void handle_key(unsigned char ch, EventModifiers mods)
{
    if (ch == 0x1b || ((mods & cmdKey) && ch == '.')) {
        if (g_serial_active) serial_cancel();
        if (g_mp_active) mp_cancel();
        return;
    }
    if ((mods & cmdKey) && (ch == 'q' || ch == 'Q')) {
        if (g_serial_active) serial_cancel();
        if (g_mp_active) mp_cancel();
        g_running = false;
        return;
    }
    switch (ch) {
    case '1':
        serial_start();
        break;
    case '2':
        mp_start();
        break;
    case '3':
        set_status("No-WNE healthy compute (5 s)...");
        log_line("NO_WNE_BEGIN ticks=%lu", (unsigned long)TickCount());
        watchdog_healthy_no_wne_compute(5u);
        set_status("No-WNE healthy compute finished");
        log_line("NO_WNE_END ticks=%lu", (unsigned long)TickCount());
        break;
    case '4':
        watchdog_modal_dialog();
        break;
    case '5':
        watchdog_mid_toolbox_delay(480u);
        break;
    case '6':
        watchdog_ppc_spin_ee_on(6u);
        break;
    case '7':
        watchdog_ppc_spin_msr_ee_off(13u);
        break;
    case '8':
        watchdog_68k_dr_spin(false);
        break;
    case '9':
        watchdog_68k_dr_spin(true);
        break;
    default:
        break;
    }
}

int main(void)
{
    Rect bounds;
    MenuHandle apple_menu, file_menu;
    EventRecord ev;

    InitGraf(&qd.thePort);
    InitFonts();
    InitWindows();
    InitMenus();
    TEInit();
    InitDialogs(NULL);
    InitCursor();

    Str255 p_apple, p_file, p_items, p_title;
    cstr_to_pstr("\024", p_apple);
    cstr_to_pstr("File", p_file);
    cstr_to_pstr("Quit/Q;Cancel/.;-", p_items);
    cstr_to_pstr("WatchdogProbe", p_title);

    apple_menu = NewMenu(kAppleMenuID, p_apple);
    AppendResMenu(apple_menu, 'DRVR');
    InsertMenu(apple_menu, 0);
    file_menu = NewMenu(kFileMenuID, p_file);
    AppendMenu(file_menu, p_items);
    InsertMenu(file_menu, 0);
    DrawMenuBar();

    SetRect(&bounds, 16, 48, 576, 308);
    g_win = NewCWindow(NULL, &bounds, p_title, true,
                       documentProc, (WindowPtr)-1, true, 0);
    if (g_win == NULL) return 1;

    g_initial_freemem = (UInt32)FreeMem();
    resolve_apis();
    log_open();
    log_line("PROBE_INIT mp_ok=%d ds_ok=%d freemem=%lu ticks=%lu",
             (int)g_api.mp_ok, (int)g_api.ds_ok,
             (unsigned long)g_initial_freemem, (unsigned long)TickCount());
    start_heartbeat_task();
    draw_window();

    while (g_running) {
        Boolean got = WaitNextEvent(everyEvent, &ev, g_serial_active ? 0 : 1, NULL);
        if (got) {
            switch (ev.what) {
            case keyDown:
            case autoKey:
                handle_key((unsigned char)(ev.message & charCodeMask), ev.modifiers);
                break;
            case mouseDown: {
                WindowPtr hit_win = NULL;
                short part = FindWindow(ev.where, &hit_win);
                if (part == inMenuBar) {
                    long mres = MenuSelect(ev.where);
                    short mid = (short)(((unsigned long)mres >> 16) & 0xffffu);
                    short mitem = (short)((unsigned long)mres & 0xffffu);
                    if (mid == kFileMenuID) {
                        if (mitem == kQuitItem) {
                            handle_key('q', cmdKey);
                        } else if (mitem == kCancelItem) {
                            handle_key(0x1b, 0);
                        }
                    }
                    HiliteMenu(0);
                } else if (part == inGoAway && hit_win == g_win) {
                    if (TrackGoAway(hit_win, ev.where)) {
                        handle_key('q', cmdKey);
                    }
                } else if (part == inDrag && hit_win == g_win) {
                    DragWindow(hit_win, ev.where, &qd.screenBits.bounds);
                }
                break;
            }
            case updateEvt:
                if ((WindowPtr)ev.message == g_win) {
                    BeginUpdate(g_win);
                    draw_window();
                    EndUpdate(g_win);
                }
                break;
            default:
                break;
            }
        }
        if (g_serial_active) {
            serial_step_once();
        }
        if (g_mp_active) {
            mp_poll_completion(false);
        }
    }

    stop_heartbeat_task();
    log_line("PROBE_EXIT serial_ok=%u serial_cancel=%u mp_ok=%u mp_cancel=%u hb=%lu freemem_init=%lu freemem_end=%lu",
             g_serial_completes, g_serial_cancels, g_mp_completes, g_mp_cancels,
             (unsigned long)g_hb_count, (unsigned long)g_initial_freemem, (unsigned long)FreeMem());
    log_close();
    DisposeWindow(g_win);
    return 0;
}
