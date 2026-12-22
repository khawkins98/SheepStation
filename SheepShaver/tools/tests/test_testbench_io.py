#!/usr/bin/env python3
"""Offline unit tests for testbench_io.h pre-commit journal sentinel (WA-5).

Clean-room JIT SMC edge matrix, IRQ-sleep jump-cache check, and crash-resilient
guest-testbench pre-commit journal.

Behavioral/contract inspiration (Tier 2, zero code copied): Ptolemy v1.0-gold
(dadanobel/ptolemy, commit 0f2112f4686204bd01d5a381d0adaee706b013ab,
guest/antiochus/cpu/smc.py, tests/jit-irq-flush.c, guest/antiochus/os9/main.c,
GPL-2.0-or-later):
  - Pre-written "FAIL interrupted" + FlushVol sentinel before risky guest calls.
"""

from __future__ import annotations

import re
import subprocess
import tempfile
import unittest
from dataclasses import dataclass
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[1]
GUEST_TESTBENCH = TOOLS / "guest-testbench"

_INTERRUPTED_RE = re.compile(r"^FAIL\s+(\S+)\s+interrupted$")
_VERDICT_RE = re.compile(r"^(PASS|FAIL)\s+(\S+)(?:\s+(.*))?$")


@dataclass(frozen=True)
class JournalParseResult:
    interrupted_tags: list[str]
    passed_tags: list[str]
    failed_tags: list[str]

    @property
    def ok(self) -> bool:
        return not self.interrupted_tags and not self.failed_tags


def parse_testbench_journal_log(text: str) -> JournalParseResult:
    """Parse a guest-testbench journal log, flagging uncommitted interrupted lines."""
    interrupted: list[str] = []
    passed: list[str] = []
    failed: list[str] = []
    for raw_line in text.splitlines():
        line = raw_line.strip()
        if not line:
            continue
        m_int = _INTERRUPTED_RE.match(line)
        if m_int:
            interrupted.append(m_int.group(1))
            continue
        m_v = _VERDICT_RE.match(line)
        if m_v:
            status, tag = m_v.group(1), m_v.group(2)
            if status == "PASS":
                passed.append(tag)
            else:
                failed.append(tag)
    return JournalParseResult(
        interrupted_tags=interrupted,
        passed_tags=passed,
        failed_tags=failed,
    )


def verify_pixel_witness_journal(
    text: str,
    required_receipts: tuple[str, ...] = ("NEG_CONTROL",),
) -> tuple[bool, JournalParseResult, list[str]]:
    """Validate a pixel-witness journal and require explicit mandatory receipts."""
    parsed = parse_testbench_journal_log(text)
    errors: list[str] = []
    if parsed.interrupted_tags:
        errors.append(f"interrupted tests: {','.join(parsed.interrupted_tags)}")
    if parsed.failed_tags:
        errors.append(f"failed tests: {','.join(parsed.failed_tags)}")
    passed_set = set(parsed.passed_tags)
    for req in required_receipts:
        if req not in passed_set:
            errors.append(f"missing required PASS receipt: {req}")
    if not parsed.passed_tags:
        errors.append("no PASS verdicts recorded")
    return not errors, parsed, errors


HOST_STUB_PREAMBLE = r"""
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef uint8_t Boolean;
typedef int16_t OSErr;
typedef uint16_t UInt16;
typedef uint32_t UInt32;
typedef int32_t LONGINT;
typedef unsigned char Str63[64];
typedef unsigned char Str255[256];
typedef void *UniversalProcPtr;
typedef UInt32 ProcInfoType;

enum { noErr = 0, fnfErr = -43, dupFNErr = -48, ioErr = -36 };
enum { fsRdWrPerm = 3, fsFromStart = 1, smSystemScript = 0 };
enum { kCStackBased = 1, kFourByteCode = 3 };

typedef struct FSSpec {
    short vRefNum;
    long parID;
    Str63 name;
} FSSpec;

typedef struct HParamBlockRec {
    struct {
        unsigned char *ioNamePtr;
        short ioVolIndex;
        short ioVRefNum;
    } volumeParam;
} HParamBlockRec;

static char g_test_file_path[512];
static FILE *g_open_fp = NULL;
static unsigned g_flush_count = 0;

static inline OSErr gt_document_beside_me(const unsigned char *pname, FSSpec *spec) {
    (void)pname;
    memset(spec, 0, sizeof *spec);
    spec->vRefNum = 7;
    return noErr;
}

static inline OSErr PBHGetVInfoSync(HParamBlockRec *pb) {
    if (pb->volumeParam.ioVolIndex == 1 && pb->volumeParam.ioNamePtr != NULL) {
        const char *name = "TestOut";
        size_t n = strlen(name);
        pb->volumeParam.ioNamePtr[0] = (unsigned char)n;
        memcpy(pb->volumeParam.ioNamePtr + 1, name, n);
        pb->volumeParam.ioVRefNum = 7;
        return noErr;
    }
    return fnfErr;
}

static inline OSErr FSMakeFSSpec(short vref, long dir, const unsigned char *pname, FSSpec *spec) {
    (void)dir; (void)pname;
    memset(spec, 0, sizeof *spec);
    spec->vRefNum = vref;
    return noErr;
}

static inline OSErr FSpCreate(const FSSpec *spec, uint32_t creator, uint32_t type, short script) {
    (void)spec; (void)creator; (void)type; (void)script;
    return noErr;
}

static inline OSErr FSpOpenDF(const FSSpec *spec, short perm, short *refnum) {
    (void)spec; (void)perm;
    g_open_fp = fopen(g_test_file_path, "w+b");
    if (!g_open_fp) return ioErr;
    *refnum = 1;
    return noErr;
}

static inline OSErr SetEOF(short refnum, long logEOF) {
    (void)refnum;
    if (!g_open_fp) return ioErr;
    fflush(g_open_fp);
    if (ftruncate(fileno(g_open_fp), (off_t)logEOF) != 0) return ioErr;
    return noErr;
}

static inline OSErr GetFPos(short refnum, long *pos) {
    (void)refnum;
    if (!g_open_fp || !pos) return ioErr;
    long p = ftell(g_open_fp);
    if (p < 0) return ioErr;
    *pos = p;
    return noErr;
}

static inline OSErr SetFPos(short refnum, short mode, long off) {
    (void)refnum; (void)mode;
    if (!g_open_fp) return ioErr;
    return fseek(g_open_fp, off, SEEK_SET) == 0 ? noErr : ioErr;
}

static inline OSErr FSWrite(short refnum, LONGINT *cnt, const void *buf) {
    (void)refnum;
    if (!g_open_fp || !cnt) return ioErr;
    size_t want = (size_t)*cnt;
    size_t wrote = fwrite(buf, 1, want, g_open_fp);
    *cnt = (LONGINT)wrote;
    return wrote == want ? noErr : ioErr;
}

static inline OSErr FlushVol(const void *name, short vref) {
    (void)name; (void)vref;
    if (g_open_fp) fflush(g_open_fp);
    ++g_flush_count;
    return noErr;
}

static inline OSErr FSClose(short refnum) {
    (void)refnum;
    if (g_open_fp) {
        fclose(g_open_fp);
        g_open_fp = NULL;
    }
    return noErr;
}

#define GT_READ_LOWMEM32(addr) 0u
static inline void MakeDataExecutable(void *p, unsigned long l) { (void)p; (void)l; }
static inline UInt32 CallUniversalProc(UniversalProcPtr u, ProcInfoType i, ...) {
    (void)u; (void)i; return 0u;
}
#define TESTBENCH_NO_FILESYSTEM 1
#define TESTBENCH_DISABLE_STATIC_ASSERTS 1
#include "testbench_io.h"
"""

HOST_HARNESS_MAIN = HOST_STUB_PREAMBLE + r"""
#include <assert.h>

static void read_disk_text(const char *path, char *out, size_t cap) {
    FILE *fp = fopen(path, "rb");
    assert(fp != NULL);
    size_t n = fread(out, 1, cap - 1, fp);
    fclose(fp);
    out[n] = '\0';
}

int main(int argc, char **argv) {
    assert(argc == 2);
    snprintf(g_test_file_path, sizeof g_test_file_path, "%s", argv[1]);

    TbLog log;
    long pos = -1;
    char disk[1024];

    assert(tb_log_open(&log, "journal.txt", 16u));
    tb_log_line(&log, "BEGIN suite=rave");
    tb_log_flush(&log);

    /* 1. Begin without commit leaves interrupted sentinel flushed on disk. */
    unsigned flushes_before = g_flush_count;
    assert(tb_journal_begin(&log, "GOURAUD", &pos));
    assert(pos >= 0);
    assert(g_flush_count == flushes_before + 1u);
    read_disk_text(g_test_file_path, disk, sizeof disk);
    assert(strcmp(disk, "BEGIN suite=rave\nFAIL GOURAUD interrupted\n") == 0);

    /* 2. Commit overwrites with shorter PASS line and truncates trailing bytes. */
    assert(tb_journal_commit(&log, pos, "PASS", "GOURAUD max=0"));
    assert(g_flush_count == flushes_before + 2u);
    read_disk_text(g_test_file_path, disk, sizeof disk);
    assert(strcmp(disk, "BEGIN suite=rave\nPASS GOURAUD max=0\n") == 0);

    /* 3. Second begin without commit leaves uncommitted sentinel on simulated crash. */
    long pos2 = -1;
    assert(tb_journal_begin(&log, "ZTEST", &pos2));
    read_disk_text(g_test_file_path, disk, sizeof disk);
    assert(strcmp(disk, "BEGIN suite=rave\nPASS GOURAUD max=0\nFAIL ZTEST interrupted\n") == 0);

    tb_log_close(&log);
    printf("PASS testbench_io_journal\n");
    return 0;
}
"""


class TestbenchIoJournalTest(unittest.TestCase):
    def test_c_journal_begin_and_commit_on_disk(self):
        with tempfile.TemporaryDirectory() as tmp:
            tdir = Path(tmp)
            src = tdir / "tb_journal_test.c"
            src.write_text(HOST_HARNESS_MAIN, encoding="utf-8")
            bin_path = tdir / "tb_journal_test"
            comp = subprocess.run(
                [
                    "cc", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-multichar",
                    "-I", str(tdir),
                    "-I", str(GUEST_TESTBENCH),
                    "-I", str(TOOLS / "guest-tools-launcher"),
                    str(src), "-o", str(bin_path),
                ],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(comp.returncode, 0, comp.stdout + comp.stderr)
            out_file = tdir / "journal.txt"
            run = subprocess.run([str(bin_path), str(out_file)], capture_output=True, text=True, timeout=30)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            self.assertIn("PASS testbench_io_journal", run.stdout)

            parsed = parse_testbench_journal_log(out_file.read_text(encoding="utf-8"))
            self.assertFalse(parsed.ok)
            self.assertEqual(parsed.passed_tags, ["GOURAUD"])
            self.assertEqual(parsed.interrupted_tags, ["ZTEST"])

    def test_journal_parser_verdicts(self):
        clean = parse_testbench_journal_log("BEGIN suite\nPASS GOURAUD max=0\nPASS ZTEST max=1\n")
        self.assertTrue(clean.ok)
        self.assertEqual(clean.passed_tags, ["GOURAUD", "ZTEST"])
        self.assertEqual(clean.interrupted_tags, [])

        crashed = parse_testbench_journal_log("PASS GOURAUD max=0\nFAIL ALPHA interrupted\n")
        self.assertFalse(crashed.ok)
        self.assertEqual(crashed.interrupted_tags, ["ALPHA"])

        failed = parse_testbench_journal_log("FAIL HAZE bad=3\n")
        self.assertFalse(failed.ok)
        self.assertEqual(failed.failed_tags, ["HAZE"])

    def test_pixel_witness_requires_neg_control_receipt(self):
        good = (
            "PASS NEG_CONTROL bad=1 max=255\n"
            "PASS RAVE_GOURAUD bad=0 max=1\n"
            "PASS GL_GOURAUD hw_kat=0/0 sw_kat=0/0 hw_sw=0/0\n"
        )
        ok, parsed, errors = verify_pixel_witness_journal(
            good, required_receipts=("NEG_CONTROL", "RAVE_GOURAUD", "GL_GOURAUD")
        )
        self.assertTrue(ok, errors)
        self.assertEqual(parsed.interrupted_tags, [])

        no_neg = "PASS RAVE_GOURAUD bad=0 max=1\n"
        ok2, _, errors2 = verify_pixel_witness_journal(no_neg)
        self.assertFalse(ok2)
        self.assertTrue(any("NEG_CONTROL" in e for e in errors2))

        crashed = "PASS NEG_CONTROL bad=1 max=255\nFAIL RAVE_ZTEST interrupted\n"
        ok3, _, errors3 = verify_pixel_witness_journal(crashed)
        self.assertFalse(ok3)
        self.assertTrue(any("interrupted" in e for e in errors3))


if __name__ == "__main__":
    unittest.main()
