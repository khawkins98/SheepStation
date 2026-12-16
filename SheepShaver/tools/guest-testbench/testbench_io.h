/*
 * Shared HFS volume log writer for Retro68 guest testbench apps.
 * Opens <TestOut>:<filename> if a writable "TestOut" volume is mounted,
 * otherwise writes :<filename> beside the application.
 *
 * Clean-room JIT SMC edge matrix, IRQ-sleep jump-cache check, and crash-resilient
 * guest-testbench pre-commit journal.
 *
 * Behavioral/contract inspiration (Tier 2, zero code copied): Ptolemy v1.0-gold
 * (dadanobel/ptolemy, commit 0f2112f4686204bd01d5a381d0adaee706b013ab,
 * guest/antiochus/cpu/smc.py, tests/jit-irq-flush.c, guest/antiochus/os9/main.c,
 * GPL-2.0-or-later):
 *   - Mid-block in-flight isync, page-end cross-page rewrite loop, and same-line
 *     data writes with mftb degradation telemetry;
 *   - Immediate post-IRQ-flush jump-cache zeroing check on first re-entry;
 *   - Pre-written "FAIL interrupted" + FlushVol sentinel before risky guest calls.
 */
#ifndef TESTBENCH_IO_H
#define TESTBENCH_IO_H

#include "testbench_report.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

typedef struct TbLog {
    short refnum;
    short vrefnum;
    Boolean open;
    unsigned flush_interval;
    unsigned pending_lines;
} TbLog;

static inline Boolean tb_find_named_volume(const char *target_name, short *out_vref)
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

static inline Boolean tb_log_open(TbLog *log, const char *filename, unsigned flush_interval)
{
    FSSpec spec;
    Str255 pname;
    short vref = 0;
    OSErr err;

    memset(log, 0, sizeof *log);
    log->flush_interval = flush_interval ? flush_interval : 1u;
    gt_cstr_to_pstr(filename, pname);

    if (tb_find_named_volume("TestOut", &vref)) {
        err = FSMakeFSSpec(vref, 2L /* fsRtDirID */, pname, &spec);
    } else {
        err = gt_document_beside_me(pname, &spec);
    }
    if (err != noErr && err != fnfErr) {
        return false;
    }
    err = FSpCreate(&spec, 'NSTB', 'TEXT', smSystemScript);
    if (err != noErr && err != dupFNErr) {
        return false;
    }
    err = FSpOpenDF(&spec, fsRdWrPerm, &log->refnum);
    if (err != noErr) {
        return false;
    }
    (void)SetEOF(log->refnum, 0);
    log->vrefnum = spec.vRefNum;
    log->open = true;
    return true;
}

static inline void tb_log_flush(TbLog *log)
{
    if (!log->open) {
        return;
    }
    (void)FlushVol(NULL, log->vrefnum);
    log->pending_lines = 0u;
}

static inline void tb_log_line(TbLog *log, const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    int n;
    LONGINT cnt;

    if (!log->open) {
        return;
    }
    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof buf - 2, fmt, ap);
    va_end(ap);
    if (n < 0) {
        return;
    }
    if ((size_t)n > sizeof buf - 2) {
        n = (int)(sizeof buf - 2);
    }
    buf[n++] = '\n';
    buf[n] = '\0';
    cnt = (LONGINT)n;
    (void)FSWrite(log->refnum, &cnt, buf);
    if (++log->pending_lines >= log->flush_interval) {
        tb_log_flush(log);
    }
}

static inline void tb_log_close(TbLog *log)
{
    if (!log->open) {
        return;
    }
    tb_log_flush(log);
    (void)FSClose(log->refnum);
    log->open = false;
}

static inline Boolean tb_journal_begin(TbLog *log, const char *tag, long *out_pos)
{
    char buf[512];
    long pos = 0;
    int n;
    LONGINT cnt;

    if (log == NULL || !log->open || tag == NULL || tag[0] == '\0' || out_pos == NULL) {
        return false;
    }
    if (GetFPos(log->refnum, &pos) != noErr) {
        return false;
    }
    n = snprintf(buf, sizeof buf - 2, "FAIL %s interrupted", tag);
    if (n < 0) {
        return false;
    }
    if ((size_t)n > sizeof buf - 2) {
        n = (int)(sizeof buf - 2);
    }
    buf[n++] = '\n';
    buf[n] = '\0';
    cnt = (LONGINT)n;
    if (FSWrite(log->refnum, &cnt, buf) != noErr) {
        return false;
    }
    tb_log_flush(log);
    *out_pos = pos;
    return true;
}

static inline Boolean tb_journal_commit(TbLog *log, long start_pos,
                                        const char *status, const char *detail)
{
    char buf[512];
    int n;
    LONGINT cnt;

    if (log == NULL || !log->open || start_pos < 0 || status == NULL || status[0] == '\0') {
        return false;
    }
    if (SetFPos(log->refnum, fsFromStart, start_pos) != noErr) {
        return false;
    }
    if (detail != NULL && detail[0] != '\0') {
        n = snprintf(buf, sizeof buf - 2, "%s %s", status, detail);
    } else {
        n = snprintf(buf, sizeof buf - 2, "%s", status);
    }
    if (n < 0) {
        return false;
    }
    if ((size_t)n > sizeof buf - 2) {
        n = (int)(sizeof buf - 2);
    }
    buf[n++] = '\n';
    buf[n] = '\0';
    cnt = (LONGINT)n;
    if (FSWrite(log->refnum, &cnt, buf) != noErr) {
        return false;
    }
    (void)SetEOF(log->refnum, start_pos + (long)cnt);
    tb_log_flush(log);
    return true;
}

#endif /* TESTBENCH_IO_H */
