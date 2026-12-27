/*
 * mixedmode_live_probe.c - Issue #205 Section 9 Anchor C live guest probe.
 *
 * Extends #209's offline Mixed-Mode callback contract to live Mac OS 9.2.2
 * (v02.28) execution using only public Mac OS 9 Toolbox and Mixed Mode Manager
 * APIs (no testbench headers, no emulator opcodes, no host-signature reads). Exercises:
 *   1. real_rd: compiler-emitted TVector (nonzero r2) + 2-arg RoutineDescriptor
 *   2. synth_rd: guest-owned PPCProcDescriptor TVector with a distinct nonzero
 *      synthetic TOC (0xCAFEBABE != caller_r2) + 2-arg RoutineDescriptor
 *   3. neg_toc: independent live mutant perturbing TVector rtoc -> 0xCAFEBABF
 *   4. neg_swap: independent live mutant swapping (arg1, arg0) order
 *
 * Results are written to "mixedmode_live_probe.txt" on a mounted "TestOut"
 * volume (or beside the application otherwise). After flushing and closing the
 * journal, a small result window titled "MixedMode Done" or "MixedMode Fail"
 * stays open until a key/click or 30 seconds so the live runner can observe
 * completion cleanly and return foreground ownership to Finder.
 */
#include <Multiverse.h>

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define PROBE_SCHEMA "mixedmode-live-probe-v1"
#define PROBE_ID "mixedmode-live-callback-v1"
#define OUTPUT_NAME "mixedmode_live_probe.txt"

enum {
    /* kCStackBased | 4B result | 2 x 4B stack params */
    kTwoArgCProcInfo = 0x000003F1u,
    kArg0 = 0x13572468u,
    kArg1 = 0x24681357u,
    kSyntheticToc = 0xCAFEBABEu,
    kMutatedToc = 0xCAFEBABFu,
    kHoldTicks = 1800u
};

typedef struct CalleeObs {
    uint32_t seen_r2;
    uint32_t seen_a;
    uint32_t seen_b;
    uint32_t seen_r1;
} CalleeObs;

typedef struct Journal {
    short refnum;
    short vrefnum;
    Boolean open;
    Boolean io_failed;
} Journal;

static volatile CalleeObs g_real_obs = {0u, 0u, 0u, 0u};
static volatile CalleeObs g_synth_obs = {0u, 0u, 0u, 0u};
static volatile CalleeObs g_mut_obs = {0u, 0u, 0u, 0u};

static void cstr_to_pstr(const char *src, Str255 dst)
{
    size_t len = strlen(src);
    if (len > 255u) {
        len = 255u;
    }
    dst[0] = (unsigned char)len;
    if (len > 0u) {
        memcpy(dst + 1, src, len);
    }
}

static Boolean find_named_volume(const char *target_name, short *out_vref)
{
    HParamBlockRec pb;
    Str63 vname;
    short idx;
    size_t tlen = strlen(target_name);

    for (idx = 1; idx <= 32; ++idx) {
        memset(&pb, 0, sizeof pb);
        memset(vname, 0, sizeof vname);
        pb.volumeParam.ioNamePtr = vname;
        pb.volumeParam.ioVolIndex = idx;
        if (PBHGetVInfoSync(&pb) != noErr) {
            break;
        }
        if ((size_t)vname[0] == tlen && memcmp(vname + 1, target_name, tlen) == 0) {
            *out_vref = pb.volumeParam.ioVRefNum;
            return true;
        }
    }
    return false;
}

static OSErr doc_beside_me(ConstStr255Param filename, FSSpec *out_spec)
{
    ProcessSerialNumber psn;
    ProcessInfoRec info;
    FSSpec app_spec;
    OSErr err;

    err = GetCurrentProcess(&psn);
    if (err != noErr) {
        return err;
    }
    memset(&info, 0, sizeof info);
    memset(&app_spec, 0, sizeof app_spec);
    info.processInfoLength = sizeof info;
    info.processAppSpec = &app_spec;
    err = GetProcessInformation(&psn, &info);
    if (err != noErr) {
        return err;
    }
    return FSMakeFSSpec(app_spec.vRefNum, app_spec.parID, filename, out_spec);
}

static Boolean journal_open(Journal *j)
{
    FSSpec spec;
    Str255 pname;
    short vref = 0;
    OSErr err;

    memset(j, 0, sizeof *j);
    cstr_to_pstr(OUTPUT_NAME, pname);
    if (find_named_volume("TestOut", &vref)) {
        err = FSMakeFSSpec(vref, 2L /* fsRtDirID */, pname, &spec);
    } else {
        err = doc_beside_me(pname, &spec);
    }
    if (err != noErr && err != fnfErr) {
        return false;
    }
    err = FSpCreate(&spec, 'NSMM', 'TEXT', smSystemScript);
    if (err != noErr && err != dupFNErr) {
        return false;
    }
    err = FSpOpenDF(&spec, fsRdWrPerm, &j->refnum);
    if (err != noErr) {
        return false;
    }
    (void)SetEOF(j->refnum, 0);
    j->vrefnum = spec.vRefNum;
    j->open = true;
    return true;
}

static void jline(Journal *j, const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    int n;
    LONGINT cnt;

    if (!j->open) {
        return;
    }
    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof buf - 2u, fmt, ap);
    va_end(ap);
    if (n < 0) {
        j->io_failed = true;
        return;
    }
    if ((size_t)n > sizeof buf - 2u) {
        n = (int)(sizeof buf - 2u);
    }
    buf[n++] = '\n';
    buf[n] = '\0';
    cnt = (LONGINT)n;
    if (FSWrite(j->refnum, &cnt, buf) != noErr) {
        j->io_failed = true;
    }
    (void)FlushVol(NULL, j->vrefnum);
}

static void journal_close(Journal *j)
{
    if (!j->open) {
        return;
    }
    (void)FlushVol(NULL, j->vrefnum);
    if (FSClose(j->refnum) != noErr) {
        j->io_failed = true;
    }
    j->open = false;
}

static void emit_gestalt(Journal *j, const char *key, OSType selector, Boolean hex)
{
    LONGINT val = 0;
    OSErr err = Gestalt(selector, &val);
    if (err != noErr) {
        jline(j, "%s=unavailable(err=%d)", key, (int)err);
    } else if (hex) {
        jline(j, "%s=0x%04lx", key, (unsigned long)(uint32_t)val);
    } else {
        jline(j, "%s=%ld", key, (long)val);
    }
}

__attribute__((noinline))
static uint32_t expected_result(uint32_t a, uint32_t b, uint32_t r2_val)
{
    return ((a * 3u) ^ b) + (r2_val & 0xFFFFu);
}

__attribute__((noinline))
static uint32_t real_toc_callee(uint32_t a, uint32_t b)
{
    uint32_t r2_val = 0u;
    uint32_t r1_val = 0u;
    __asm__ volatile("mr %0, 2" : "=r"(r2_val) : : "memory");
    __asm__ volatile("mr %0, 1" : "=r"(r1_val) : : "memory");
    g_real_obs.seen_r2 = r2_val;
    g_real_obs.seen_a = a;
    g_real_obs.seen_b = b;
    g_real_obs.seen_r1 = r1_val;
    return expected_result(a, b, r2_val);
}

__attribute__((noinline))
static uint32_t synthetic_toc_callee(uint32_t obs_addr, uint32_t b)
{
    /*
     * Deliberately touches zero TOC globals and makes zero calls because r2
     * holds a synthetic nonzero TOC (0xCAFEBABE / 0xCAFEBABF). All constants
     * fit in 16-bit PPC immediates so GCC emits no TOC constant-pool loads.
     */
    uint32_t r2_val = 0u;
    uint32_t r1_val = 0u;
    volatile CalleeObs *obs = (volatile CalleeObs *)(uintptr_t)obs_addr;
    __asm__ volatile("mr %0, 2" : "=r"(r2_val) : : "memory");
    __asm__ volatile("mr %0, 1" : "=r"(r1_val) : : "memory");
    obs->seen_r2 = r2_val;
    obs->seen_a = obs_addr;
    obs->seen_b = b;
    obs->seen_r1 = r1_val;
    return ((obs_addr * 3u) ^ b) + (r2_val & 0xFFFFu);
}

static void hold_result_window(Boolean ok)
{
    Rect r = {60, 40, 120, 320};
    WindowPtr w = NewCWindow(NULL, &r,
                             ok ? (ConstStringPtr)"\016MixedMode Done"
                                : (ConstStringPtr)"\016MixedMode Fail",
                             true, 4 /* noGrowDocProc */, (WindowPtr)-1L, false, 0);
    unsigned long deadline = TickCount() + kHoldTicks;

    while ((long)(TickCount() - deadline) < 0) {
        EventRecord ev;
        if (WaitNextEvent(everyEvent, &ev, 6, NULL)) {
            if (ev.what == keyDown || ev.what == autoKey || ev.what == mouseDown) {
                break;
            }
            if (ev.what == updateEvt) {
                BeginUpdate((WindowPtr)ev.message);
                EndUpdate((WindowPtr)ev.message);
            }
        }
    }
    if (w != NULL) {
        DisposeWindow(w);
    }
}

int main(void)
{
    Journal j;
    uint32_t caller_r2_before = 0u;
    uint32_t caller_r1_before = 0u;
    uint32_t real_r2_after = 0u;
    uint32_t real_r1_after = 0u;
    uint32_t synth_r2_after = 0u;
    uint32_t synth_r1_after = 0u;
    uint32_t mut_r2_after = 0u;
    uint32_t mut_r1_after = 0u;
    uint32_t swap_r2_after = 0u;
    uint32_t swap_r1_after = 0u;
    uint32_t real_res = 0u;
    uint32_t synth_res = 0u;
    uint32_t mut_res = 0u;
    uint32_t swap_res = 0u;
    uint32_t expected_real_toc = 0u;
    uint32_t expected_real_res = 0u;
    uint32_t expected_synth_res = 0u;
    uint32_t synth_arg0 = (uint32_t)(uintptr_t)&g_synth_obs;
    uint32_t mut_arg0 = (uint32_t)(uintptr_t)&g_mut_obs;
    const PPCProcDescriptor *real_tv = (const PPCProcDescriptor *)(void *)real_toc_callee;
    const PPCProcDescriptor *synth_fn_tv = (const PPCProcDescriptor *)(void *)synthetic_toc_callee;
    PPCProcDescriptor custom_tv;
    PPCProcDescriptor mut_tv;
    UniversalProcPtr upp_real = NULL;
    UniversalProcPtr upp_synth = NULL;
    UniversalProcPtr upp_mut = NULL;
    Boolean real_ok = false;
    Boolean rd_header_ok = false;
    Boolean synth_ok = false;
    Boolean neg_toc_killed = false;
    Boolean neg_swap_killed = false;
    Boolean all_ok = false;

    InitGraf(&qd.thePort);
    InitFonts();
    InitWindows();
    InitMenus();
    TEInit();
    InitDialogs(NULL);
    InitCursor();

    if (!journal_open(&j)) {
        hold_result_window(false);
        return 1;
    }

    jline(&j, "schema=%s", PROBE_SCHEMA);
    jline(&j, "probe_id=%s", PROBE_ID);
    jline(&j, "probe_status=started");
    jline(&j, "ticks_start=%lu", (unsigned long)TickCount());
    emit_gestalt(&j, "gestalt_machine", 'mach', false);
    emit_gestalt(&j, "os_version", 'sysv', true);
    emit_gestalt(&j, "rom_version", 'romv', true);
    {
        LONGINT vm = 0;
        OSErr err = Gestalt('vm  ', &vm);
        if (err != noErr) {
            jline(&j, "vm_state=unavailable(err=%d)", (int)err);
        } else {
            jline(&j, "vm_state=%s", (vm & 1) ? "on" : "off");
        }
    }

    __asm__ volatile("mr %0, 2" : "=r"(caller_r2_before) : : "memory");
    __asm__ volatile("mr %0, 1" : "=r"(caller_r1_before) : : "memory");
    expected_real_toc = real_tv->rtoc;

    jline(&j, "caller_r2_before=0x%08lx", (unsigned long)caller_r2_before);
    jline(&j, "caller_r1_before=0x%08lx", (unsigned long)caller_r1_before);

    /* Case 1: real compiler-emitted TVector + 2-arg RoutineDescriptor */
    upp_real = NewRoutineDescriptor((ProcPtr)real_toc_callee, kTwoArgCProcInfo, kPowerPCISA);
    if (upp_real != NULL) {
        real_res = (uint32_t)CallUniversalProc(upp_real, kTwoArgCProcInfo, kArg0, kArg1);
        __asm__ volatile("mr %0, 2" : "=r"(real_r2_after) : : "memory");
        __asm__ volatile("mr %0, 1" : "=r"(real_r1_after) : : "memory");
        expected_real_res = expected_result(kArg0, kArg1, expected_real_toc);
        /*
         * Mac OS 9's PowerPC Mixed Mode Manager tail-dispatches kPowerPCISA
         * RoutineDescriptors via bctr without pushing an intermediate frame, so
         * a leaf callee sees r1 == caller_r1_before and a frame-pushing callee
         * sees r1 < caller_r1_before (16-byte aligned in both cases).
         */
        real_ok = (expected_real_toc != 0u &&
                   g_real_obs.seen_r2 == expected_real_toc &&
                   g_real_obs.seen_a == kArg0 &&
                   g_real_obs.seen_b == kArg1 &&
                   g_real_obs.seen_r1 != 0u &&
                   g_real_obs.seen_r1 <= caller_r1_before &&
                   (g_real_obs.seen_r1 & 0xFu) == 0u &&
                   real_res == expected_real_res &&
                   real_r2_after == caller_r2_before &&
                   real_r1_after == caller_r1_before);
    }
    jline(&j, "real_rd.alloc_ok=%d", upp_real != NULL ? 1 : 0);
    jline(&j, "real_rd.expected_toc=0x%08lx", (unsigned long)expected_real_toc);
    jline(&j, "real_rd.callee_r2=0x%08lx", (unsigned long)g_real_obs.seen_r2);
    jline(&j, "real_rd.arg0=0x%08lx", (unsigned long)g_real_obs.seen_a);
    jline(&j, "real_rd.arg1=0x%08lx", (unsigned long)g_real_obs.seen_b);
    jline(&j, "real_rd.callee_r1=0x%08lx", (unsigned long)g_real_obs.seen_r1);
    jline(&j, "real_rd.retval=0x%08lx", (unsigned long)real_res);
    jline(&j, "real_rd.expected_retval=0x%08lx", (unsigned long)expected_real_res);
    jline(&j, "real_rd.caller_r2_after=0x%08lx", (unsigned long)real_r2_after);
    jline(&j, "real_rd.caller_r1_after=0x%08lx", (unsigned long)real_r1_after);
    jline(&j, "real_rd.ok=%d", real_ok ? 1 : 0);

    /* Case 2: guest-owned TVector with distinct nonzero synthetic TOC 0xCAFEBABE */
    custom_tv.code = synth_fn_tv->code;
    custom_tv.rtoc = kSyntheticToc;
    upp_synth = NewRoutineDescriptor((ProcPtr)&custom_tv, kTwoArgCProcInfo, kPowerPCISA);
    if (upp_synth != NULL) {
        const RoutineDescriptor *rd = (const RoutineDescriptor *)upp_synth;
        uint16_t trap = rd->goMixedModeTrap;
        uint8_t ver = rd->version;
        uint8_t isa = rd->routineRecords[0].ISA;
        uint32_t pinfo = (uint32_t)rd->routineRecords[0].procInfo;
        uint32_t pdesc = (uint32_t)(uintptr_t)rd->routineRecords[0].procDescriptor;
        uint32_t tv_addr = (uint32_t)(uintptr_t)&custom_tv;

        rd_header_ok = (trap == (uint16_t)MIXED_MODE_TRAP &&
                        ver == (uint8_t)kRoutineDescriptorVersion &&
                        isa == (uint8_t)kPowerPCISA &&
                        pinfo == kTwoArgCProcInfo &&
                        pdesc == tv_addr);
        jline(&j, "synth_rd.rd_trap=0x%04x", (unsigned)trap);
        jline(&j, "synth_rd.rd_version=%u", (unsigned)ver);
        jline(&j, "synth_rd.rd_isa=%u", (unsigned)isa);
        jline(&j, "synth_rd.rd_proc_info=0x%08lx", (unsigned long)pinfo);
        jline(&j, "synth_rd.rd_proc_desc_matches_tv=%d", pdesc == tv_addr ? 1 : 0);

        synth_res = (uint32_t)CallUniversalProc(upp_synth, kTwoArgCProcInfo, synth_arg0, kArg1);
        __asm__ volatile("mr %0, 2" : "=r"(synth_r2_after) : : "memory");
        __asm__ volatile("mr %0, 1" : "=r"(synth_r1_after) : : "memory");
        expected_synth_res = expected_result(synth_arg0, kArg1, kSyntheticToc);
        synth_ok = (rd_header_ok &&
                    kSyntheticToc != 0u &&
                    kSyntheticToc != caller_r2_before &&
                    g_synth_obs.seen_r2 == kSyntheticToc &&
                    g_synth_obs.seen_a == synth_arg0 &&
                    g_synth_obs.seen_b == kArg1 &&
                    g_synth_obs.seen_r1 != 0u &&
                    g_synth_obs.seen_r1 <= caller_r1_before &&
                    (g_synth_obs.seen_r1 & 0xFu) == 0u &&
                    synth_res == expected_synth_res &&
                    synth_r2_after == caller_r2_before &&
                    synth_r1_after == caller_r1_before);
    }
    jline(&j, "synth_rd.alloc_ok=%d", upp_synth != NULL ? 1 : 0);
    jline(&j, "synth_rd.expected_toc=0x%08lx", (unsigned long)kSyntheticToc);
    jline(&j, "synth_rd.callee_r2=0x%08lx", (unsigned long)g_synth_obs.seen_r2);
    jline(&j, "synth_rd.arg0=0x%08lx", (unsigned long)g_synth_obs.seen_a);
    jline(&j, "synth_rd.expected_arg0=0x%08lx", (unsigned long)synth_arg0);
    jline(&j, "synth_rd.arg1=0x%08lx", (unsigned long)g_synth_obs.seen_b);
    jline(&j, "synth_rd.expected_arg1=0x%08lx", (unsigned long)kArg1);
    jline(&j, "synth_rd.callee_r1=0x%08lx", (unsigned long)g_synth_obs.seen_r1);
    jline(&j, "synth_rd.retval=0x%08lx", (unsigned long)synth_res);
    jline(&j, "synth_rd.expected_retval=0x%08lx", (unsigned long)expected_synth_res);
    jline(&j, "synth_rd.caller_r2_after=0x%08lx", (unsigned long)synth_r2_after);
    jline(&j, "synth_rd.caller_r1_after=0x%08lx", (unsigned long)synth_r1_after);
    jline(&j, "synth_rd.ok=%d", synth_ok ? 1 : 0);

    /* Case 3 (live negative control): perturb guest TVector rtoc -> 0xCAFEBABF */
    mut_tv.code = synth_fn_tv->code;
    mut_tv.rtoc = kMutatedToc;
    upp_mut = NewRoutineDescriptor((ProcPtr)&mut_tv, kTwoArgCProcInfo, kPowerPCISA);
    if (upp_mut != NULL) {
        uint32_t baseline_for_mut_arg = expected_result(mut_arg0, kArg1, kSyntheticToc);
        uint32_t expected_mut_res = expected_result(mut_arg0, kArg1, kMutatedToc);
        mut_res = (uint32_t)CallUniversalProc(upp_mut, kTwoArgCProcInfo, mut_arg0, kArg1);
        __asm__ volatile("mr %0, 2" : "=r"(mut_r2_after) : : "memory");
        __asm__ volatile("mr %0, 1" : "=r"(mut_r1_after) : : "memory");
        neg_toc_killed = (g_mut_obs.seen_r2 == kMutatedToc &&
                          g_mut_obs.seen_r2 != kSyntheticToc &&
                          g_mut_obs.seen_a == mut_arg0 &&
                          g_mut_obs.seen_b == kArg1 &&
                          mut_res == expected_mut_res &&
                          mut_res != baseline_for_mut_arg &&
                          mut_r2_after == caller_r2_before &&
                          mut_r1_after == caller_r1_before);
        jline(&j, "neg_toc.baseline_retval=0x%08lx", (unsigned long)baseline_for_mut_arg);
        jline(&j, "neg_toc.expected_mut_retval=0x%08lx", (unsigned long)expected_mut_res);
    }
    jline(&j, "neg_toc.mutated_toc=0x%08lx", (unsigned long)kMutatedToc);
    jline(&j, "neg_toc.callee_r2=0x%08lx", (unsigned long)g_mut_obs.seen_r2);
    jline(&j, "neg_toc.arg0=0x%08lx", (unsigned long)g_mut_obs.seen_a);
    jline(&j, "neg_toc.expected_arg0=0x%08lx", (unsigned long)mut_arg0);
    jline(&j, "neg_toc.arg1=0x%08lx", (unsigned long)g_mut_obs.seen_b);
    jline(&j, "neg_toc.retval=0x%08lx", (unsigned long)mut_res);
    jline(&j, "neg_toc.caller_r2_after=0x%08lx", (unsigned long)mut_r2_after);
    jline(&j, "neg_toc.caller_r1_after=0x%08lx", (unsigned long)mut_r1_after);
    jline(&j, "neg_toc.killed=%d", neg_toc_killed ? 1 : 0);

    /* Case 4 (live negative control): swap (arg1, arg0) order through upp_real */
    if (upp_real != NULL) {
        uint32_t expected_swap_res = expected_result(kArg1, kArg0, expected_real_toc);
        swap_res = (uint32_t)CallUniversalProc(upp_real, kTwoArgCProcInfo, kArg1, kArg0);
        __asm__ volatile("mr %0, 2" : "=r"(swap_r2_after) : : "memory");
        __asm__ volatile("mr %0, 1" : "=r"(swap_r1_after) : : "memory");
        neg_swap_killed = (g_real_obs.seen_r2 == expected_real_toc &&
                           g_real_obs.seen_a == kArg1 &&
                           g_real_obs.seen_b == kArg0 &&
                           swap_res == expected_swap_res &&
                           swap_res != expected_real_res &&
                           swap_r2_after == caller_r2_before &&
                           swap_r1_after == caller_r1_before);
        jline(&j, "neg_swap.expected_swap_retval=0x%08lx", (unsigned long)expected_swap_res);
    }
    jline(&j, "neg_swap.callee_r2=0x%08lx", (unsigned long)g_real_obs.seen_r2);
    jline(&j, "neg_swap.arg0=0x%08lx", (unsigned long)g_real_obs.seen_a);
    jline(&j, "neg_swap.arg1=0x%08lx", (unsigned long)g_real_obs.seen_b);
    jline(&j, "neg_swap.retval=0x%08lx", (unsigned long)swap_res);
    jline(&j, "neg_swap.baseline_retval=0x%08lx", (unsigned long)expected_real_res);
    jline(&j, "neg_swap.caller_r2_after=0x%08lx", (unsigned long)swap_r2_after);
    jline(&j, "neg_swap.caller_r1_after=0x%08lx", (unsigned long)swap_r1_after);
    jline(&j, "neg_swap.killed=%d", neg_swap_killed ? 1 : 0);

    if (upp_mut != NULL) {
        DisposeRoutineDescriptor(upp_mut);
    }
    if (upp_synth != NULL) {
        DisposeRoutineDescriptor(upp_synth);
    }
    if (upp_real != NULL) {
        DisposeRoutineDescriptor(upp_real);
    }

    all_ok = (real_ok && synth_ok && neg_toc_killed && neg_swap_killed && !j.io_failed);
    jline(&j, "ticks_end=%lu", (unsigned long)TickCount());
    jline(&j, "mixedmode_contract=%s", all_ok ? "pass" : "fail");
    jline(&j, "probe_status=%s", !j.io_failed ? "complete" : "incomplete");
    journal_close(&j);

    hold_result_window(all_ok);
    return all_ok ? 0 : 1;
}
