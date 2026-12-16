/*
 * In-guest Sound Input Manager (.AppleSoundInput) verification probe.
 *
 * Opens the default sound input device via SPBOpenDevice("", siWritePermission),
 * queries active channel/sample-rate info, synchronously records 4096 bytes of
 * PCM via SPBRecord, verifies non-zero signal variance/amplitude (e.g. from
 * NS_SOUNDIN_TEST_TONE=1 or live microphone), logs details to soundin.txt, and
 * emits [SHEEPSTATION-TESTBENCH]rc=... over OP_DEBUG_STR.
 */
#include "testbench_io.h"

#include <stdint.h>

enum {
    kSiWritePermission = 1,
    kSiSampleRate = 0x73726174UL,      /* 'srat' */
    kSiSampleSize = 0x7373697aUL,      /* 'ssiz' */
    kSiNumberChannels = 0x6368616eUL,  /* 'chan' */
    kSiContinuous = 0x636f6e74UL       /* 'cont' */
};

#pragma pack(push, 2)
typedef struct TestSPB {
    SInt32 inRefNum;
    UInt32 count;
    UInt32 milliseconds;
    UInt32 bufferLength;
    Ptr bufferPtr;
    void *completionRoutine;
    void *interruptRoutine;
    SInt32 userLong;
    OSErr error;
    SInt32 unused1;
} TestSPB;
#pragma pack(pop)

_Static_assert(sizeof(TestSPB) == 38, "TestSPB must match 68k Sound Manager SPB (38 bytes)");

int main(void)
{
    TbLog log;
    LONGINT in_ref = 0;
    OSErr err;
    UInt32 rc = 1u;
    uint8_t buf[8192];
    TestSPB spb;
    SInt16 num_ch = 0, sample_sz = 0, cont = 0;
    Fixed sample_rate = 0;
    uint32_t non_zero = 0u;
    uint32_t distinct = 0u;
    uint32_t i;

    gt_init_toolbox();
    (void)tb_log_open(&log, "soundin.txt", 4u);

    {
        INTEGER idx;
        for (idx = 1; idx <= 4; idx++) {
            Str255 dev_name;
            Handle icon_h = NULL;
            OSErr ierr;
            dev_name[0] = 0;
            ierr = SPBGetIndexedDevice(idx, dev_name, &icon_h);
            if (icon_h != NULL) {
                DisposeHandle(icon_h);
            }
            if (ierr == noErr) {
                char cname[256];
                uint8_t n = dev_name[0];
                memcpy(cname, dev_name + 1, n);
                cname[n] = '\0';
                tb_log_line(&log, "IDX %d name=%s", (int)idx, cname);
            } else {
                tb_log_line(&log, "IDX %d err=%d", (int)idx, (int)ierr);
                if (idx > 1) break;
            }
        }
    }

    err = SPBOpenDevice((ConstStringPtr)"\p", kSiWritePermission, &in_ref);
    if (err != noErr || in_ref == 0) {
        INTEGER drvr_ref = 0;
        OSErr derr = OpenDriver((ConstStringPtr)"\p.AppleSoundInput", &drvr_ref);
        volatile uintptr_t addr_cnt = 0x01D2u;
        volatile uintptr_t addr_base = 0x011Cu;
        uint16_t unit_cnt = *(const volatile uint16_t *)addr_cnt;
        const volatile uint32_t *utable = (const volatile uint32_t *)(uintptr_t)(*(const volatile uint32_t *)addr_base);
        uint32_t ut4 = (utable != NULL && unit_cnt > 4u) ? utable[4] : 0u;
        Handle rh = GetNamedResource(0x44525652UL /*'DRVR'*/, (ConstStr255Param)"\p.AppleSoundInput");
        INTEGER rid = -999;
        if (rh != NULL) {
            ResType rtype = 0;
            Str255 rname;
            GetResInfo(rh, &rid, &rtype, rname);
        }
        tb_log_line(&log, "FAIL SPBOpenDevice err=%d ref=%ld drvr_err=%d drvr_ref=%d unit_cnt=%u ut4=0x%08lx rsrc=%p rid=%d",
                    (int)err, (long)in_ref, (int)derr, (int)drvr_ref,
                    (unsigned)unit_cnt, (unsigned long)ut4, (void *)rh, (int)rid);
        goto done;
    }

    (void)SPBGetDeviceInfo(in_ref, kSiNumberChannels, (Ptr)&num_ch);
    (void)SPBGetDeviceInfo(in_ref, kSiSampleSize, (Ptr)&sample_sz);
    (void)SPBGetDeviceInfo(in_ref, kSiSampleRate, (Ptr)&sample_rate);
    (void)SPBGetDeviceInfo(in_ref, kSiContinuous, (Ptr)&cont);
    tb_log_line(&log, "INFO ref=%ld ch=%d bits=%d rate=0x%08lx cont=%d",
                (long)in_ref, (int)num_ch, (int)sample_sz,
                (unsigned long)sample_rate, (int)cont);

    memset(buf, 0, sizeof(buf));
    memset(&spb, 0, sizeof(spb));
    spb.inRefNum = in_ref;
    spb.count = 4096u;
    spb.milliseconds = 0u;
    spb.bufferLength = sizeof(buf);
    spb.bufferPtr = (Ptr)buf;

    err = SPBRecord(&spb, false);
    if (err != noErr || spb.error != noErr) {
        tb_log_line(&log, "FAIL SPBRecord err=%d spb.error=%d count=%lu",
                    (int)err, (int)spb.error, (unsigned long)spb.count);
        (void)SPBCloseDevice(in_ref);
        goto done;
    }

    for (i = 0; i < spb.count && i < sizeof(buf); i++) {
        if (buf[i] != 0u) {
            non_zero++;
        }
        if (i > 0 && buf[i] != buf[i - 1u]) {
            distinct++;
        }
    }

    (void)SPBCloseDevice(in_ref);
    if (spb.count == 0u || non_zero < 16u || distinct < 4u) {
        tb_log_line(&log, "FAIL PCM empty count=%lu nz=%lu dist=%lu",
                    (unsigned long)spb.count, (unsigned long)non_zero,
                    (unsigned long)distinct);
        goto done;
    }

    tb_log_line(&log, "PASS count=%lu nz=%lu dist=%lu",
                (unsigned long)spb.count, (unsigned long)non_zero,
                (unsigned long)distinct);
    rc = 0u;

done:
    tb_log_close(&log);
    if (gt_host_present()) {
        (void)tb_report_auto(rc);
    }
    return (int)rc;
}
