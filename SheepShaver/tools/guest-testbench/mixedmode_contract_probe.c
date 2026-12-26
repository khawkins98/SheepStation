#include "testbench_io.h"

#include <MixedMode.h>
#include <stdint.h>

enum {
    kTwoArgCProcInfo = 0x000003F1u, /* kCStackBased | 4B result | 2 x 4B stack params */
    kArg0 = 0x13572468u,
    kArg1 = 0x24681357u,
    kSyntheticToc = 0xCAFEBABEu
};

typedef struct CalleeObs {
    uint32_t seen_r2;
    uint32_t seen_a;
    uint32_t seen_b;
    uint32_t seen_r1;
} CalleeObs;

static volatile CalleeObs g_real_obs = {0, 0, 0, 0};
static volatile CalleeObs g_synth_obs = {0, 0, 0, 0};

__attribute__((noinline))
static uint32_t expected_result(uint32_t a, uint32_t b, uint32_t r2_val)
{
    return ((a * 3u) ^ b) + (r2_val & 0xFFFFu);
}

__attribute__((noinline))
static uint32_t real_toc_callee(uint32_t a, uint32_t b)
{
    uint32_t r2_val = 0;
    uint32_t r1_val = 0;
    __asm__ volatile("mr %0, 2" : "=r"(r2_val));
    __asm__ volatile("mr %0, 1" : "=r"(r1_val));
    g_real_obs.seen_r2 = r2_val;
    g_real_obs.seen_a = a;
    g_real_obs.seen_b = b;
    g_real_obs.seen_r1 = r1_val;
    return expected_result(a, b, r2_val);
}

__attribute__((noinline))
static uint32_t synthetic_toc_callee(uint32_t obs_addr, uint32_t b)
{
    /* Deliberately touches no TOC globals because r2 holds kSyntheticToc. */
    uint32_t r2_val = 0;
    uint32_t r1_val = 0;
    volatile CalleeObs *obs = (volatile CalleeObs *)(uintptr_t)obs_addr;
    __asm__ volatile("mr %0, 2" : "=r"(r2_val));
    __asm__ volatile("mr %0, 1" : "=r"(r1_val));
    obs->seen_r2 = r2_val;
    obs->seen_a = obs_addr;
    obs->seen_b = b;
    obs->seen_r1 = r1_val;
    return ((obs_addr * 3u) ^ b) + (r2_val & 0xFFFFu);
}

int main(void)
{
    TbLog journal;
    uint32_t caller_r2_before = 0;
    uint32_t caller_r2_after = 0;
    uint32_t caller_r1_before = 0;
    uint32_t caller_r1_after = 0;
    uint32_t real_res = 0;
    uint32_t synth_res = 0;
    uint32_t expected_real_toc = 0;
    uint32_t synth_arg0 = (uint32_t)(uintptr_t)&g_synth_obs;
    const PPCProcDescriptor *real_tv = (const PPCProcDescriptor *)(void *)real_toc_callee;
    const PPCProcDescriptor *synth_fn_tv = (const PPCProcDescriptor *)(void *)synthetic_toc_callee;
    PPCProcDescriptor custom_tv;
    UniversalProcPtr upp_real = NULL;
    UniversalProcPtr upp_synth = NULL;
    Boolean ok = true;

    gt_init_toolbox();
    if (!tb_log_open(&journal, "mixedmode_contract.txt", 1))
        return 1;
    tb_log_line(&journal, "app-entry");

    __asm__ volatile("mr %0, 2" : "=r"(caller_r2_before));
    __asm__ volatile("mr %0, 1" : "=r"(caller_r1_before));
    expected_real_toc = real_tv->rtoc;

    upp_real = NewRoutineDescriptor((ProcPtr)real_toc_callee, kTwoArgCProcInfo, kPowerPCISA);
    if (!upp_real) {
        tb_log_line(&journal, "fail new-rd-real");
        tb_log_close(&journal);
        return 1;
    }
    real_res = (uint32_t)CallUniversalProc(upp_real, kTwoArgCProcInfo, kArg0, kArg1);
    __asm__ volatile("mr %0, 2" : "=r"(caller_r2_after));
    __asm__ volatile("mr %0, 1" : "=r"(caller_r1_after));

    if (expected_real_toc == 0 || g_real_obs.seen_r2 != expected_real_toc ||
        g_real_obs.seen_a != kArg0 || g_real_obs.seen_b != kArg1 ||
        g_real_obs.seen_r1 == 0 || g_real_obs.seen_r1 >= caller_r1_before ||
        real_res != expected_result(kArg0, kArg1, expected_real_toc) ||
        caller_r2_after != caller_r2_before || caller_r1_after != caller_r1_before) {
        ok = false;
    }
    tb_log_line(&journal,
                "real-rd expected_toc=%08lx seen_r2=%08lx a=%08lx b=%08lx "
                "r1=%08lx/%08lx res=%08lx caller_r2=%08lx/%08lx",
                (unsigned long)expected_real_toc, (unsigned long)g_real_obs.seen_r2,
                (unsigned long)g_real_obs.seen_a, (unsigned long)g_real_obs.seen_b,
                (unsigned long)g_real_obs.seen_r1, (unsigned long)caller_r1_before,
                (unsigned long)real_res, (unsigned long)caller_r2_before, (unsigned long)caller_r2_after);

    custom_tv.code = synth_fn_tv->code;
    custom_tv.rtoc = kSyntheticToc;
    upp_synth = NewRoutineDescriptor((ProcPtr)&custom_tv, kTwoArgCProcInfo, kPowerPCISA);
    if (!upp_synth) {
        DisposeRoutineDescriptor(upp_real);
        tb_log_line(&journal, "fail new-rd-synth");
        tb_log_close(&journal);
        return 1;
    }
    synth_res = (uint32_t)CallUniversalProc(upp_synth, kTwoArgCProcInfo, synth_arg0, kArg1);
    __asm__ volatile("mr %0, 2" : "=r"(caller_r2_after));
    __asm__ volatile("mr %0, 1" : "=r"(caller_r1_after));
    if (g_synth_obs.seen_r2 != kSyntheticToc ||
        g_synth_obs.seen_a != synth_arg0 || g_synth_obs.seen_b != kArg1 ||
        g_synth_obs.seen_r1 == 0 || g_synth_obs.seen_r1 >= caller_r1_before ||
        synth_res != expected_result(synth_arg0, kArg1, kSyntheticToc) ||
        caller_r2_after != caller_r2_before || caller_r1_after != caller_r1_before) {
        ok = false;
    }
    tb_log_line(&journal,
                "synth-rd toc=%08lx seen_r2=%08lx a=%08lx b=%08lx r1=%08lx/%08lx "
                "res=%08lx caller_r2=%08lx/%08lx caller_r1=%08lx/%08lx ok=%d",
                (unsigned long)kSyntheticToc, (unsigned long)g_synth_obs.seen_r2,
                (unsigned long)g_synth_obs.seen_a, (unsigned long)g_synth_obs.seen_b,
                (unsigned long)g_synth_obs.seen_r1, (unsigned long)caller_r1_before,
                (unsigned long)synth_res, (unsigned long)caller_r2_before, (unsigned long)caller_r2_after,
                (unsigned long)caller_r1_before, (unsigned long)caller_r1_after, (int)ok);

    DisposeRoutineDescriptor(upp_synth);
    DisposeRoutineDescriptor(upp_real);
    tb_log_line(&journal, ok ? "mixedmode-contract=pass" : "mixedmode-contract=fail");
    tb_log_close(&journal);
    return ok ? 0 : 1;
}
