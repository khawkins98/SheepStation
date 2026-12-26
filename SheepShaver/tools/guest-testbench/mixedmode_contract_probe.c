#include "testbench_io.h"

#include <MixedMode.h>
#include <stdint.h>

enum {
    kTwoArgCProcInfo = 0x000003F1u, /* kCStackBased | 4B result | 2 x 4B stack params */
    kArg0 = 0x13572468u,
    kArg1 = 0x24681357u,
    kSyntheticToc = 0xCAFEBABEu
};

static volatile uint32_t g_real_seen_r2 = 0;
static volatile uint32_t g_real_seen_a = 0;
static volatile uint32_t g_real_seen_b = 0;

__attribute__((noinline))
static uint32_t real_toc_callee(uint32_t a, uint32_t b)
{
    uint32_t r2_val = 0;
    __asm__ volatile("mr %0, 2" : "=r"(r2_val));
    g_real_seen_r2 = r2_val;
    g_real_seen_a = a;
    g_real_seen_b = b;
    return (a ^ b) + (r2_val & 0xFFFFu);
}

__attribute__((noinline))
static uint32_t synthetic_toc_callee(uint32_t a, uint32_t b)
{
    /* Deliberately touches no TOC globals because r2 holds kSyntheticToc. */
    uint32_t r2_val = 0;
    __asm__ volatile("mr %0, 2" : "=r"(r2_val));
    return (a ^ b) + (r2_val & 0xFFFFu);
}

int main(void)
{
    TbLog journal;
    uint32_t caller_r2_before = 0;
    uint32_t caller_r2_after = 0;
    uint32_t real_res = 0;
    uint32_t synth_res = 0;
    uint32_t expected_real_toc = 0;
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
    expected_real_toc = real_tv->rtoc;

    upp_real = NewRoutineDescriptor((ProcPtr)real_toc_callee, kTwoArgCProcInfo, kPowerPCISA);
    if (!upp_real) {
        tb_log_line(&journal, "fail new-rd-real");
        tb_log_close(&journal);
        return 1;
    }
    real_res = (uint32_t)CallUniversalProc(upp_real, kTwoArgCProcInfo, kArg0, kArg1);
    __asm__ volatile("mr %0, 2" : "=r"(caller_r2_after));

    if (expected_real_toc == 0 || g_real_seen_r2 != expected_real_toc ||
        g_real_seen_a != kArg0 || g_real_seen_b != kArg1 ||
        real_res != ((kArg0 ^ kArg1) + (expected_real_toc & 0xFFFFu)) ||
        caller_r2_after != caller_r2_before) {
        ok = false;
    }
    tb_log_line(&journal, "real-rd expected_toc=%08lx seen_r2=%08lx a=%08lx b=%08lx res=%08lx caller_r2=%08lx/%08lx",
                (unsigned long)expected_real_toc, (unsigned long)g_real_seen_r2,
                (unsigned long)g_real_seen_a, (unsigned long)g_real_seen_b,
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
    synth_res = (uint32_t)CallUniversalProc(upp_synth, kTwoArgCProcInfo, kArg0, kArg1);
    __asm__ volatile("mr %0, 2" : "=r"(caller_r2_after));
    if (synth_res != ((kArg0 ^ kArg1) + (kSyntheticToc & 0xFFFFu)) ||
        caller_r2_after != caller_r2_before) {
        ok = false;
    }
    tb_log_line(&journal, "synth-rd toc=%08lx res=%08lx caller_r2=%08lx/%08lx ok=%d",
                (unsigned long)kSyntheticToc, (unsigned long)synth_res,
                (unsigned long)caller_r2_before, (unsigned long)caller_r2_after, (int)ok);

    DisposeRoutineDescriptor(upp_synth);
    DisposeRoutineDescriptor(upp_real);
    tb_log_line(&journal, ok ? "mixedmode-contract=pass" : "mixedmode-contract=fail");
    tb_log_close(&journal);
    return ok ? 0 : 1;
}
