/*
 * CST-style PowerPC atomics & Multiprocessing Services contention stress suite.
 * Design precedent: SheepStation CST pattern (BEGIN / EXPECT / fixed-seed PRNG / RESULT / SUITE END)
 * reporting via TestbenchReport ([SHEEPSTATION-TESTBENCH]) when gt_host_present() holds,
 * plus flushing output to TestOut:cst_log.txt.
 */
#include "testbench_io.h"

#include <stdint.h>

enum {
    kPowerPCCFragArch = 0x70777063u, /* 'pwpc' */
    kDurationForever = 0x7fffffff,
    kNumMpWorkers = 4,
    kWorkerIters = 4000,
    kSingleIters = 20000
};

typedef SInt32 OSStatus;
typedef UInt32 ItemCount;
typedef UInt32 ByteCount;
typedef UInt32 OptionBits;

typedef struct OpaqueMPTaskID *MPTaskID;
typedef struct OpaqueMPSemaphoreID *MPSemaphoreID;
typedef struct OpaqueMPCriticalRegionID *MPCriticalRegionID;
typedef struct OpaqueMPQueueID *MPQueueID;
typedef OSStatus (*MpTaskProc)(void *parameter);

typedef SInt32 (*FnIncrementAtomic)(SInt32 *value);
typedef SInt32 (*FnDecrementAtomic)(SInt32 *value);
typedef SInt32 (*FnAddAtomic)(SInt32 amount, SInt32 *value);
typedef Boolean (*FnCompareAndSwap)(UInt32 oldVal, UInt32 newVal, UInt32 *value);
typedef UInt32 (*FnBitOpAtomic)(UInt32 mask, UInt32 *value);

typedef Boolean (*FnMPIsFullyInitialized)(void);
typedef ItemCount (*FnMPProcessors)(void);
typedef OSStatus (*FnMPCreateTask)(MpTaskProc, void *, ByteCount, MPQueueID, void *, void *, OptionBits, MPTaskID *);
typedef void (*FnMPExit)(OSStatus);
typedef void (*FnMPYield)(void);
typedef OSStatus (*FnMPCreateSemaphore)(UInt32, UInt32, MPSemaphoreID *);
typedef OSStatus (*FnMPDeleteSemaphore)(MPSemaphoreID);
typedef OSStatus (*FnMPSignalSemaphore)(MPSemaphoreID);
typedef OSStatus (*FnMPWaitOnSemaphore)(MPSemaphoreID, SInt32);
typedef OSStatus (*FnMPCreateCriticalRegion)(MPCriticalRegionID *);
typedef OSStatus (*FnMPDeleteCriticalRegion)(MPCriticalRegionID);
typedef OSStatus (*FnMPEnterCriticalRegion)(MPCriticalRegionID, SInt32);
typedef OSStatus (*FnMPExitCriticalRegion)(MPCriticalRegionID);
typedef OSStatus (*FnMPCreateQueue)(MPQueueID *);
typedef OSStatus (*FnMPDeleteQueue)(MPQueueID);
typedef OSStatus (*FnMPNotifyQueue)(MPQueueID, void *, void *, void *);
typedef OSStatus (*FnMPWaitOnQueue)(MPQueueID, void **, void **, void **, SInt32);

static struct {
    Boolean ds_ok;
    FnIncrementAtomic IncrementAtomic;
    FnDecrementAtomic DecrementAtomic;
    FnAddAtomic AddAtomic;
    FnCompareAndSwap CompareAndSwap;
    FnBitOpAtomic BitAndAtomic;
    FnBitOpAtomic BitOrAtomic;
    FnBitOpAtomic BitXorAtomic;

    Boolean mp_ok;
    FnMPIsFullyInitialized MPIsFullyInitialized;
    FnMPProcessors MPProcessors;
    FnMPProcessors MPProcessorsScheduled;
    FnMPCreateTask MPCreateTask;
    FnMPExit MPExit;
    FnMPYield MPYield;
    FnMPCreateSemaphore MPCreateSemaphore;
    FnMPDeleteSemaphore MPDeleteSemaphore;
    FnMPSignalSemaphore MPSignalSemaphore;
    FnMPWaitOnSemaphore MPWaitOnSemaphore;
    FnMPCreateCriticalRegion MPCreateCriticalRegion;
    FnMPDeleteCriticalRegion MPDeleteCriticalRegion;
    FnMPEnterCriticalRegion MPEnterCriticalRegion;
    FnMPExitCriticalRegion MPExitCriticalRegion;
    FnMPCreateQueue MPCreateQueue;
    FnMPDeleteQueue MPDeleteQueue;
    FnMPNotifyQueue MPNotifyQueue;
    FnMPWaitOnQueue MPWaitOnQueue;
} gApi;

static uint32_t xorshift32(uint32_t *state)
{
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

static Boolean lookup_sym(ConnectionID conn, const char *name, void **fn_out)
{
    Str255 pname;
    Ptr sym = NULL;
    SymClass cls = 0;
    gt_cstr_to_pstr(name, pname);
    if (FindSymbol(conn, pname, &sym, &cls) != noErr || sym == NULL) {
        return false;
    }
    *fn_out = (void *)sym;
    return true;
}

static void resolve_cfm_apis(void)
{
    ConnectionID ds_conn = NULL;
    ConnectionID mp_conn = NULL;
    Ptr main_addr = NULL;
    Str255 err_name;

    if (GetSharedLibrary("\pDriverServicesLib", kPowerPCCFragArch, kReferenceCFrag,
                         &ds_conn, &main_addr, err_name) == noErr) {
        gApi.ds_ok =
            lookup_sym(ds_conn, "IncrementAtomic", (void **)&gApi.IncrementAtomic) &&
            lookup_sym(ds_conn, "DecrementAtomic", (void **)&gApi.DecrementAtomic) &&
            lookup_sym(ds_conn, "AddAtomic", (void **)&gApi.AddAtomic) &&
            lookup_sym(ds_conn, "CompareAndSwap", (void **)&gApi.CompareAndSwap) &&
            lookup_sym(ds_conn, "BitAndAtomic", (void **)&gApi.BitAndAtomic) &&
            lookup_sym(ds_conn, "BitOrAtomic", (void **)&gApi.BitOrAtomic) &&
            lookup_sym(ds_conn, "BitXorAtomic", (void **)&gApi.BitXorAtomic);
    }
    if (GetSharedLibrary("\pMPLibrary", kPowerPCCFragArch, kReferenceCFrag,
                         &mp_conn, &main_addr, err_name) == noErr) {
        gApi.mp_ok =
            lookup_sym(mp_conn, "_MPIsFullyInitialized", (void **)&gApi.MPIsFullyInitialized) &&
            lookup_sym(mp_conn, "MPProcessors", (void **)&gApi.MPProcessors) &&
            lookup_sym(mp_conn, "MPProcessorsScheduled", (void **)&gApi.MPProcessorsScheduled) &&
            lookup_sym(mp_conn, "MPCreateTask", (void **)&gApi.MPCreateTask) &&
            lookup_sym(mp_conn, "MPExit", (void **)&gApi.MPExit) &&
            lookup_sym(mp_conn, "MPYield", (void **)&gApi.MPYield) &&
            lookup_sym(mp_conn, "MPCreateSemaphore", (void **)&gApi.MPCreateSemaphore) &&
            lookup_sym(mp_conn, "MPDeleteSemaphore", (void **)&gApi.MPDeleteSemaphore) &&
            lookup_sym(mp_conn, "MPSignalSemaphore", (void **)&gApi.MPSignalSemaphore) &&
            lookup_sym(mp_conn, "MPWaitOnSemaphore", (void **)&gApi.MPWaitOnSemaphore) &&
            lookup_sym(mp_conn, "MPCreateCriticalRegion", (void **)&gApi.MPCreateCriticalRegion) &&
            lookup_sym(mp_conn, "MPDeleteCriticalRegion", (void **)&gApi.MPDeleteCriticalRegion) &&
            lookup_sym(mp_conn, "MPEnterCriticalRegion", (void **)&gApi.MPEnterCriticalRegion) &&
            lookup_sym(mp_conn, "MPExitCriticalRegion", (void **)&gApi.MPExitCriticalRegion) &&
            lookup_sym(mp_conn, "MPCreateQueue", (void **)&gApi.MPCreateQueue) &&
            lookup_sym(mp_conn, "MPDeleteQueue", (void **)&gApi.MPDeleteQueue) &&
            lookup_sym(mp_conn, "MPNotifyQueue", (void **)&gApi.MPNotifyQueue) &&
            lookup_sym(mp_conn, "MPWaitOnQueue", (void **)&gApi.MPWaitOnQueue);
    }
}

static inline uint32_t llsc_cas32(volatile uint32_t *ptr, uint32_t expected, uint32_t desired, Boolean *swapped)
{
    uint32_t oldv;
    uint32_t ok = 0;
    __asm__ volatile(
        "1:\n\t"
        "lwarx  %0, 0, %2\n\t"
        "cmpw   %0, %3\n\t"
        "bne-   2f\n\t"
        "stwcx. %4, 0, %2\n\t"
        "bne-   1b\n\t"
        "li     %1, 1\n\t"
        "isync\n\t"
        "2:"
        : "=&r"(oldv), "+r"(ok)
        : "r"(ptr), "r"(expected), "r"(desired)
        : "cr0", "memory");
    *swapped = (Boolean)(ok != 0);
    return oldv;
}

static inline uint32_t llsc_fetch_add32(volatile uint32_t *ptr, uint32_t delta)
{
    uint32_t oldv, nextv;
    __asm__ volatile(
        "1:\n\t"
        "lwarx  %0, 0, %2\n\t"
        "add    %1, %0, %3\n\t"
        "stwcx. %1, 0, %2\n\t"
        "bne-   1b\n\t"
        "isync"
        : "=&r"(oldv), "=&r"(nextv)
        : "r"(ptr), "r"(delta)
        : "cr0", "memory");
    return oldv;
}

static uint32_t llsc_stolen_reservation_test(volatile uint32_t *target, volatile uint32_t *other)
{
    uint32_t loaded = 0;
    uint32_t cr0 = 0;
    uint32_t dummy = 0x12345678u;
    /* Reserve target, then overwrite reservation with another lwarx on `other`,
     * then attempt stwcx. on `target`: CR0.EQ MUST be 0 and *target unchanged. */
    __asm__ volatile(
        "lwarx  %0, 0, %2\n\t"
        "lwarx  %0, 0, %3\n\t"
        "stwcx. %4, 0, %2\n\t"
        "mfcr   %1"
        : "=&r"(loaded), "=&r"(cr0)
        : "r"(target), "r"(other), "r"(dummy)
        : "cr0", "memory");
    (void)loaded;
    return cr0;
}

static int run_cst_01_llsc_single(TbLog *log)
{
    volatile uint32_t cell = 0u;
    volatile uint32_t decoy = 0xaaaaaaaau;
    uint32_t rng = 0x9a37b9b1u;
    uint32_t expected_sum = 0u;
    Boolean ok = false;
    uint32_t cr0;
    int i;

    tb_log_line(log, "CST-01 BEGIN lwarx_stwcx_single");
    tb_log_line(log, "EXPECT stolen_eq=0 cas_mismatch_rejected=1 fetch_add_exact=1");

    cell = 0x11223344u;
    cr0 = llsc_stolen_reservation_test(&cell, &decoy);
    if ((cr0 & 0x20000000u) != 0u || cell != 0x11223344u) {
        tb_log_line(log, "EXPECT-END");
        tb_log_line(log, "RESULT FAIL test=CST-01 reason=stolen_reservation_wrote cr0=0x%08x cell=0x%08x",
                    (unsigned)cr0, (unsigned)cell);
        return 1;
    }

    cell = 0x55667788u;
    (void)llsc_cas32(&cell, 0x12345678u, 0x99999999u, &ok);
    if (ok || cell != 0x55667788u) {
        tb_log_line(log, "EXPECT-END");
        tb_log_line(log, "RESULT FAIL test=CST-01 reason=cas_mismatch_wrote ok=%u cell=0x%08x",
                    (unsigned)ok, (unsigned)cell);
        return 1;
    }

    cell = 0u;
    for (i = 0; i < kSingleIters; ++i) {
        uint32_t d = (xorshift32(&rng) & 0xffu) + 1u;
        uint32_t prev = llsc_fetch_add32(&cell, d);
        if (prev != expected_sum) {
            tb_log_line(log, "EXPECT-END");
            tb_log_line(log, "RESULT FAIL test=CST-01 iter=%d prev=%u exp=%u",
                        i, (unsigned)prev, (unsigned)expected_sum);
            return 1;
        }
        expected_sum += d;
    }
    if (cell != expected_sum) {
        tb_log_line(log, "EXPECT-END");
        tb_log_line(log, "RESULT FAIL test=CST-01 final=%u exp=%u", (unsigned)cell, (unsigned)expected_sum);
        return 1;
    }
    tb_log_line(log, "EXPECT-END");
    tb_log_line(log, "RESULT PASS test=CST-01 iters=%d final=0x%08x", kSingleIters, (unsigned)cell);
    return 0;
}

static int run_cst_02_llsc_array(TbLog *log)
{
    volatile uint32_t arr[64];
    uint32_t shadow[64];
    uint32_t rng = 0x13579bdfu;
    int i;

    tb_log_line(log, "CST-02 BEGIN lwarx_stwcx_array");
    tb_log_line(log, "EXPECT all_64_words_match=1");

    for (i = 0; i < 64; ++i) {
        arr[i] = shadow[i] = (uint32_t)i * 0x01010101u;
    }
    for (i = 0; i < kSingleIters; ++i) {
        uint32_t r = xorshift32(&rng);
        uint32_t idx = r & 63u;
        uint32_t delta = ((r >> 8) & 0x3ffu) + 1u;
        uint32_t oldv = shadow[idx];
        Boolean swapped = false;
        uint32_t got = llsc_cas32(&arr[idx], oldv, oldv ^ delta, &swapped);
        if (!swapped || got != oldv) {
            tb_log_line(log, "EXPECT-END");
            tb_log_line(log, "RESULT FAIL test=CST-02 iter=%d idx=%u swapped=%u got=0x%08x exp=0x%08x",
                        i, (unsigned)idx, (unsigned)swapped, (unsigned)got, (unsigned)oldv);
            return 1;
        }
        shadow[idx] = oldv ^ delta;
    }
    for (i = 0; i < 64; ++i) {
        if (arr[i] != shadow[i]) {
            tb_log_line(log, "EXPECT-END");
            tb_log_line(log, "RESULT FAIL test=CST-02 mismatch idx=%d got=0x%08x exp=0x%08x",
                        i, (unsigned)arr[i], (unsigned)shadow[i]);
            return 1;
        }
    }
    tb_log_line(log, "EXPECT-END");
    tb_log_line(log, "RESULT PASS test=CST-02 words=64 iters=%d", kSingleIters);
    return 0;
}

static int run_cst_03_driverservices_atomics(TbLog *log)
{
    SInt32 v = 10;
    UInt32 bits = 0x0f0f0000u;
    SInt32 r;
    UInt32 bu;

    tb_log_line(log, "CST-03 BEGIN driverservices_atomics");
    tb_log_line(log, "EXPECT inc_dec_add_cas_bitops_exact=1");
    if (!gApi.ds_ok) {
        tb_log_line(log, "EXPECT-END");
        tb_log_line(log, "RESULT SKIP test=CST-03 reason=driverservices_unavailable");
        return 2;
    }
    r = gApi.IncrementAtomic(&v);
    if (r != 10 || v != 11) {
        tb_log_line(log, "EXPECT-END");
        tb_log_line(log, "RESULT FAIL test=CST-03 op=IncrementAtomic r=%ld v=%ld", (long)r, (long)v);
        return 1;
    }
    r = gApi.DecrementAtomic(&v);
    if (r != 11 || v != 10) {
        tb_log_line(log, "EXPECT-END");
        tb_log_line(log, "RESULT FAIL test=CST-03 op=DecrementAtomic r=%ld v=%ld", (long)r, (long)v);
        return 1;
    }
    r = gApi.AddAtomic(32, &v);
    if (r != 10 || v != 42) {
        tb_log_line(log, "EXPECT-END");
        tb_log_line(log, "RESULT FAIL test=CST-03 op=AddAtomic r=%ld v=%ld", (long)r, (long)v);
        return 1;
    }
    if (gApi.CompareAndSwap(99u, 77u, (UInt32 *)&v) || v != 42) {
        tb_log_line(log, "EXPECT-END");
        tb_log_line(log, "RESULT FAIL test=CST-03 op=CompareAndSwap_miss v=%ld", (long)v);
        return 1;
    }
    if (!gApi.CompareAndSwap(42u, 77u, (UInt32 *)&v) || v != 77) {
        tb_log_line(log, "EXPECT-END");
        tb_log_line(log, "RESULT FAIL test=CST-03 op=CompareAndSwap_hit v=%ld", (long)v);
        return 1;
    }
    bu = gApi.BitOrAtomic(0x000000ffu, &bits);
    if (bu != 0x0f0f0000u || bits != 0x0f0f00ffu) {
        tb_log_line(log, "EXPECT-END");
        tb_log_line(log, "RESULT FAIL test=CST-03 op=BitOrAtomic bu=0x%08x bits=0x%08x",
                    (unsigned)bu, (unsigned)bits);
        return 1;
    }
    bu = gApi.BitAndAtomic(0x0f0000f0u, &bits);
    if (bu != 0x0f0f00ffu || bits != 0x0f0000f0u) {
        tb_log_line(log, "EXPECT-END");
        tb_log_line(log, "RESULT FAIL test=CST-03 op=BitAndAtomic bu=0x%08x bits=0x%08x",
                    (unsigned)bu, (unsigned)bits);
        return 1;
    }
    bu = gApi.BitXorAtomic(0xffffffffu, &bits);
    if (bu != 0x0f0000f0u || bits != 0xf0ffff0fu) {
        tb_log_line(log, "EXPECT-END");
        tb_log_line(log, "RESULT FAIL test=CST-03 op=BitXorAtomic bu=0x%08x bits=0x%08x",
                    (unsigned)bu, (unsigned)bits);
        return 1;
    }
    tb_log_line(log, "EXPECT-END");
    tb_log_line(log, "RESULT PASS test=CST-03 v=%ld bits=0x%08x", (long)v, (unsigned)bits);
    return 0;
}

typedef struct MpShared {
    volatile uint32_t llsc_counter;
    SInt32 ds_counter;
    volatile uint32_t cas_lock;
    volatile int32_t pair_a;
    volatile int32_t pair_b;
    volatile uint32_t cas_anomalies;
    MPCriticalRegionID crit;
    volatile uint32_t crit_counter;
    MPSemaphoreID start_sem;
    MPQueueID done_q;
    volatile uint32_t worker_errs;
} MpShared;

static MpShared gMp;

static OSStatus mp_worker_entry(void *arg)
{
    uintptr_t wid = (uintptr_t)arg;
    int i;

    if (gApi.MPWaitOnSemaphore(gMp.start_sem, kDurationForever) != noErr) {
        llsc_fetch_add32(&gMp.worker_errs, 1u);
        gApi.MPExit(0);
        return 0;
    }
    for (i = 0; i < kWorkerIters; ++i) {
        llsc_fetch_add32(&gMp.llsc_counter, 1u);
        gApi.IncrementAtomic(&gMp.ds_counter);

        /* Spinlock using DriverServices CompareAndSwap around two invariants */
        while (!gApi.CompareAndSwap(0u, (UInt32)(wid + 1u), (UInt32 *)&gMp.cas_lock)) {
            if ((i & 15) == 0) {
                gApi.MPYield();
            }
        }
        gMp.pair_a += 1;
        gMp.pair_b -= 1;
        if (gMp.pair_a + gMp.pair_b != 0) {
            llsc_fetch_add32(&gMp.cas_anomalies, 1u);
        }
        __asm__ volatile("sync" ::: "memory");
        gMp.cas_lock = 0u;

        if (gApi.MPEnterCriticalRegion(gMp.crit, kDurationForever) == noErr) {
            gMp.crit_counter += 1u;
            gApi.MPExitCriticalRegion(gMp.crit);
        } else {
            llsc_fetch_add32(&gMp.worker_errs, 1u);
        }

        if ((i & 63) == 0) {
            gApi.MPYield();
        }
    }
    (void)gApi.MPNotifyQueue(gMp.done_q, arg, (void *)(uintptr_t)kWorkerIters, NULL);
    gApi.MPExit(0);
    return 0;
}

static int run_cst_04_mp_contention(TbLog *log)
{
    int i;
    ItemCount ncpus = 0, nsched = 0;
    OSStatus err;
    uint32_t exp_total = (uint32_t)kNumMpWorkers * (uint32_t)kWorkerIters;

    tb_log_line(log, "CST-04 BEGIN mp_services_atomics_contention");
    tb_log_line(log, "EXPECT mp_init=1 tasks=%d llsc=%u ds=%u pair_sum=0 crit=%u",
                kNumMpWorkers, (unsigned)exp_total, (unsigned)exp_total, (unsigned)exp_total);

    if (!gApi.mp_ok || !gApi.ds_ok) {
        tb_log_line(log, "EXPECT-END");
        tb_log_line(log, "RESULT SKIP test=CST-04 reason=mp_or_ds_cfm_missing mp=%u ds=%u",
                    (unsigned)gApi.mp_ok, (unsigned)gApi.ds_ok);
        return 2;
    }
    if (!gApi.MPIsFullyInitialized()) {
        tb_log_line(log, "EXPECT-END");
        tb_log_line(log, "RESULT SKIP test=CST-04 reason=mp_not_fully_initialized");
        return 2;
    }
    ncpus = gApi.MPProcessors();
    nsched = gApi.MPProcessorsScheduled();
    memset(&gMp, 0, sizeof gMp);
    if (gApi.MPCreateSemaphore(kNumMpWorkers, 0, &gMp.start_sem) != noErr ||
        gApi.MPCreateCriticalRegion(&gMp.crit) != noErr ||
        gApi.MPCreateQueue(&gMp.done_q) != noErr) {
        tb_log_line(log, "EXPECT-END");
        tb_log_line(log, "RESULT FAIL test=CST-04 reason=create_sync_objects_failed");
        return 1;
    }

    for (i = 0; i < kNumMpWorkers; ++i) {
        MPTaskID tid = NULL;
        err = gApi.MPCreateTask(mp_worker_entry, (void *)(uintptr_t)i,
                                64 * 1024, NULL, NULL, NULL, 0, &tid);
        if (err != noErr || tid == NULL) {
            tb_log_line(log, "EXPECT-END");
            tb_log_line(log, "RESULT FAIL test=CST-04 reason=MPCreateTask_failed idx=%d err=%ld", i, (long)err);
            return 1;
        }
    }
    for (i = 0; i < kNumMpWorkers; ++i) {
        (void)gApi.MPSignalSemaphore(gMp.start_sem);
    }
    for (i = 0; i < kNumMpWorkers; ++i) {
        void *p1 = NULL, *p2 = NULL, *p3 = NULL;
        err = gApi.MPWaitOnQueue(gMp.done_q, &p1, &p2, &p3, kDurationForever);
        if (err != noErr) {
            tb_log_line(log, "EXPECT-END");
            tb_log_line(log, "RESULT FAIL test=CST-04 reason=MPWaitOnQueue_failed err=%ld", (long)err);
            return 1;
        }
    }

    (void)gApi.MPDeleteQueue(gMp.done_q);
    (void)gApi.MPDeleteCriticalRegion(gMp.crit);
    (void)gApi.MPDeleteSemaphore(gMp.start_sem);

    if (gMp.llsc_counter != exp_total ||
        (uint32_t)gMp.ds_counter != exp_total ||
        gMp.pair_a != (int32_t)exp_total ||
        gMp.pair_b != -(int32_t)exp_total ||
        gMp.cas_anomalies != 0u ||
        gMp.crit_counter != exp_total ||
        gMp.worker_errs != 0u) {
        tb_log_line(log, "EXPECT-END");
        tb_log_line(log,
                    "RESULT FAIL test=CST-04 cpus=%u/%u llsc=%u ds=%ld pair=(%ld,%ld) anom=%u crit=%u errs=%u exp=%u",
                    (unsigned)ncpus, (unsigned)nsched, (unsigned)gMp.llsc_counter, (long)gMp.ds_counter,
                    (long)gMp.pair_a, (long)gMp.pair_b, (unsigned)gMp.cas_anomalies,
                    (unsigned)gMp.crit_counter, (unsigned)gMp.worker_errs, (unsigned)exp_total);
        return 1;
    }

    tb_log_line(log, "EXPECT-END");
    tb_log_line(log, "RESULT PASS test=CST-04 cpus=%u/%u workers=%d total=%u",
                (unsigned)ncpus, (unsigned)nsched, kNumMpWorkers, (unsigned)exp_total);
    return 0;
}

int main(void)
{
    TbLog log;
    int pass = 0, fail = 0, skip = 0;
    int rc, r;

    gt_init_toolbox();
    resolve_cfm_apis();

    (void)tb_log_open(&log, "cst_log.txt", 1u);
    tb_log_line(&log, "SUITE BEGIN cst_mp_atomics seed=0x9a37b9b1 host_present=%u ds_ok=%u mp_ok=%u",
                (unsigned)gt_host_present(), (unsigned)gApi.ds_ok, (unsigned)gApi.mp_ok);

    r = run_cst_01_llsc_single(&log);
    if (r == 0) ++pass; else if (r == 2) ++skip; else ++fail;

    r = run_cst_02_llsc_array(&log);
    if (r == 0) ++pass; else if (r == 2) ++skip; else ++fail;

    r = run_cst_03_driverservices_atomics(&log);
    if (r == 0) ++pass; else if (r == 2) ++skip; else ++fail;

    r = run_cst_04_mp_contention(&log);
    if (r == 0) ++pass; else if (r == 2) ++skip; else ++fail;

    tb_log_line(&log, "SUITE END pass=%d fail=%d skip=%d", pass, fail, skip);
    tb_log_close(&log);

    /* Do not let skipped CST-03/CST-04 suites certify PASS rc=0. */
    rc = (fail != 0) ? 1 : (skip != 0) ? 2 : 0;
    if (gt_host_present()) {
        (void)tb_report_auto((unsigned)rc);
    }
    return 0;
}
