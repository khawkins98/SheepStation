"""Synthetic parser controls; no guest/execution claim.

The fixed digest is a parser fixture only. Runtime must calculate a fresh
independent digest with expected_hash.c over the exact prepared word count.
"""
import unittest
from pathlib import Path
import importlib.util
import sys
import re
import shutil
import subprocess
import tempfile

_SPEC = importlib.util.spec_from_file_location(
    "ram_probe_v3_receipt", Path(__file__).resolve().parent / "experimental/newworld-ram/receipt.py")
_RECEIPT = importlib.util.module_from_spec(_SPEC)
sys.modules[_SPEC.name] = _RECEIPT
_SPEC.loader.exec_module(_RECEIPT)
Contract, parse_input, parse_receipt = _RECEIPT.Contract, _RECEIPT.parse_input, _RECEIPT.parse_receipt

NONCE = "0123456789abcdef"
HASH = "1234abcd"


def complete(contract, base):
    return {
        "nonce": contract.nonce, "verdict": "PASS", "stage": "complete", "staged_ticks": "300",
        "bytes": str(contract.bytes), "base": f"{base:08x}",
        "end": f"{base + contract.bytes:08x}",
        "written": str(contract.bytes // 4), "checked": str(contract.bytes // 4),
        "mismatches": "0", "first_bad": "0", "expected": HASH, "observed": HASH,
        "physical": f"{contract.physical:08x}", "requested_physical": f"{contract.physical:08x}",
        "min_end": f"{contract.min_end:08x}", "alloc_size": str(contract.bytes),
        "input_err": "0", "gestalt_err": "0", "mem_err": "0", "size_err": "0", "free_err": "0",
    }


def render(fields):
    return "RAMPROBEv3 " + " ".join(f"{k}={v}" for k, v in fields.items()) + "\r"


class ReceiptControls(unittest.TestCase):
    def setUp(self):
        self.contract = Contract(NONCE, 128 << 20, 64 << 20, 64 << 20)
        self.fields = complete(self.contract, 32 << 20)
        self.text = render(self.fields)

    def test_positive_exact_128_and_64_contracts(self):
        for contract, base in ((self.contract, 32 << 20),
                               (Contract(NONCE, 64 << 20, 24 << 20, 32 << 20), 24 << 20)):
            with self.subTest(capacity=contract.physical):
                self.assertEqual(parse_input(contract.render()), contract)
                self.assertEqual(parse_receipt(render(complete(contract, base)), contract, HASH)["checked"], contract.bytes // 4)

    def test_reject_inconsistent_or_failed_fields(self):
        mutations = {
            "nonce": "fedcba9876543210", "verdict": "FAIL", "stage": "allocate",
            "physical": "10000000", "requested_physical": "10000000",
            "bytes": str(32 << 20), "alloc_size": str((64 << 20) - 4096),
            "min_end": "02000000", "written": "1", "checked": "1",
            "mismatches": "1", "first_bad": "1", "expected": "1234abce",
            "observed": "1234abce", "input_err": "-50", "gestalt_err": "-5551",
            "mem_err": "-108", "size_err": "-108", "free_err": "-50",
            "base": "02000001", "end": "08000001",
            "staged_ticks": "299",
        }
        for key, value in mutations.items():
            with self.subTest(field=key):
                fields = dict(self.fields, **{key: value})
                with self.assertRaises(ValueError):
                    parse_receipt(render(fields), self.contract, HASH)

    def test_reject_self_consistent_span_below_required_end(self):
        fields = complete(self.contract, 0x3000)
        fields["min_end"] = "07000000"
        contract = Contract(NONCE, 128 << 20, 64 << 20, 112 << 20)
        with self.assertRaises(ValueError):
            parse_receipt(render(fields), contract, HASH)

    def test_reject_malformed_extra_missing_duplicate_and_trailing_data(self):
        bad = [self.text + "x", self.text + self.text,
               self.text.replace("RAMPROBEv3", "RAMPROBEv2"),
               self.text.replace("RAMPROBEv3", "RAMPROBEv1"),
               self.text.replace(" staged_ticks=300", ""),
               self.text.replace("staged_ticks=300", "staged_ticks=0300"),
               self.text.replace("staged_ticks=300", "staged_ticks=-1"),
               self.text.replace("staged_ticks=300", "staged_ticks=4294967296"),
               self.text[:-1], self.text[:-1] + " nonce=" + NONCE + "\r",
               self.text[:-1] + " extra=1\r", self.text.replace(" input_err=0", ""),
               self.text.replace("bytes=67108864", "bytes=067108864"),
               self.text.replace("physical=08000000", "physical=0800000A", 1),
               self.text.replace(" mem_err=0", " mem_err=-0"),
               self.text.replace(" stage=complete", "  stage=complete"),
               self.text.replace(" stage=complete", "\tstage=complete")]
        for text in bad:
            with self.subTest(text=text):
                with self.assertRaises(ValueError):
                    parse_receipt(text, self.contract, HASH)
        for expected in ("", "ABCDEF01", "1234abcd\n"):
            with self.assertRaises(ValueError):
                parse_receipt(self.text, self.contract, expected)

    def test_input_refuses_malformed_and_out_of_domain(self):
        valid = self.contract.render()
        bad = [valid[:-1], valid + "x", valid + valid,
               valid.replace("RAMINPUTv2", "RAMINPUTv1"),
               valid.replace(" min_end=04000000", " min_end=04000000 bytes=67108864"),
               valid.replace("bytes=67108864", "bytes=1"),
               valid.replace("bytes=67108864", "bytes=0"),
               valid.replace("physical=08000000", "physical=08000001"),
               valid.replace("min_end=04000000", "min_end=10000000"),
               valid.replace("nonce=" + NONCE, "nonce=" + NONCE.upper()),
               valid.replace("bytes=67108864", "bytes=+67108864"),
               valid.replace("bytes=67108864", "bytes=067108864")]
        for text in bad:
            with self.subTest(text=text):
                with self.assertRaises(ValueError):
                    parse_input(text)
        for args in ((NONCE, True, 4096, 0x3000), (NONCE, 1 << 20, 4096, 0x3000),
                     (NONCE, 64 << 20, 65 << 20, 32 << 20)):
            with self.assertRaises(ValueError):
                Contract(*args)

    def test_v3_staging_is_actual_elapsed_not_a_fixed_literal_or_failure_override(self):
        for ticks in (300, 301, 0xffffffff):
            fields=dict(self.fields, staged_ticks=str(ticks))
            self.assertEqual(parse_receipt(render(fields),self.contract,HASH)['staged_ticks'],ticks)
        for ticks in (0, 1, 299):
            with self.assertRaises(ValueError):
                parse_receipt(render(dict(self.fields,staged_ticks=str(ticks))),self.contract,HASH)
        # A completed staging phase does not erase a later operation failure.
        with self.assertRaises(ValueError):
            parse_receipt(render(dict(self.fields,verdict='FAIL',stage='allocate',
                                      staged_ticks='301',mem_err='-108')),self.contract,HASH)


def actual_function(source,name):
    """Compile exact guest function text, not a Python staging implementation."""
    found=re.search(r'^static [^\n]*\b'+re.escape(name)+r'\(',source,re.M)
    if found is None:raise AssertionError('actual function missing: '+name)
    begin=source.index('{',found.end());depth=0
    for end in range(begin,len(source)):
        if source[end]=='{':depth+=1
        elif source[end]=='}':
            depth-=1
            if depth==0:return source[found.start():end+1]
    raise AssertionError('actual function unterminated: '+name)


class GuestStagingControls(unittest.TestCase):
    """Native shim of source-defined helper/path only; no Mac SDK/guest/creator.

    Root must schedule execution after host release. Compilation/execution of
    these controls was UNRUN when this external proposal was authored.
    """
    @classmethod
    def setUpClass(cls):
        cls.compiler=shutil.which('cc')
        if cls.compiler is None:raise unittest.SkipTest('native C compiler unavailable; UNMEASURED')
        cls.source=(Path(__file__).resolve().parent/'experimental/newworld-ram/guest/ram_probe.c').read_text()

    def shim(self,*,mutate_helper=None,mutate_path=None):
        source=self.source
        helper=actual_function(source,'stage_before_allocation')
        if mutate_helper:helper=mutate_helper(helper)
        start=source.index('    if (!parse_input(input, inputLength, nonce,')
        end=source.index('    stage = "allocate";',start)+len('    stage = "allocate";')
        path=source[start:end]
        if mutate_path:path=mutate_path(path)
        functions='\n'.join(actual_function(source,name) for name in ('literal','hexword','decimal','parse_input'))
        defines='\n'.join(line for line in source.splitlines() if line.startswith(
            ('#define MAX_CAPACITY ','#define MIN_CAPACITY ','#define INPUT_LIMIT ','#define STAGING_TICKS ')))
        return r'''
#include <stdint.h>
#include <stddef.h>
#include <string.h>
typedef uint32_t UInt32;
typedef struct { int ignored; } EventRecord;
typedef int16_t OSErr;
enum { noErr=0, gestaltPhysicalRAMSize=1 };
static UInt32 ticks,step;
static unsigned waits,tick_reads,bad_args,gestalt_calls;
static long gestalt_physical;
static UInt32 TickCount(void) { ++tick_reads; return ticks; }
static int WaitNextEvent(unsigned mask,EventRecord *event,UInt32 sleep,void *region) {
    if (mask!=0 || event==NULL || sleep!=1 || region!=NULL) bad_args=1;
    ++waits; ticks+=step; return 0;
}
static OSErr Gestalt(int selector,long *physical) {
    ++gestalt_calls; if(selector!=gestaltPhysicalRAMSize)return -1;
    *physical=gestalt_physical; return noErr;
}
'''+defines+'\n'+helper+'\n'+functions+r'''
static UInt32 actual_preallocation_path(const char *input) {
    long inputLength=(long)strlen(input),physical=0;
    char nonce[17]={0};
    unsigned long requestedPhysical=0,bytes=0,minEnd=0,seed=0;
    OSErr inputErr=-50,gestaltErr=-1;
    UInt32 stagedTicks=0;
    const char *stage="input";
'''+path+r'''
receipt:
    (void)inputErr; (void)gestaltErr; (void)stage;
    return stagedTicks;
}
static void reset(UInt32 start,UInt32 stride) {
    ticks=start;step=stride;waits=tick_reads=bad_args=gestalt_calls=0;gestalt_physical=0x08000000;
}
int main(void) {
    UInt32 elapsed;
    const char *valid="RAMINPUTv2 nonce=0123456789abcdef physical=08000000 bytes=67108864 min_end=04000000\n";
    const char *invalid="RAMINPUTv2 nonce=0123456789abcdef physical=08000000 bytes=67108864 min_end=04000000\nx";
    reset(100,1);elapsed=stage_before_allocation();
    if(elapsed!=300 || waits!=300 || tick_reads!=301 || bad_args)return 1;
    reset(UINT32_MAX-99,1);elapsed=stage_before_allocation();
    if(elapsed!=300 || waits!=300 || tick_reads!=301 || bad_args)return 2;
    reset(100,7);elapsed=stage_before_allocation();
    if(elapsed!=301 || waits!=43 || bad_args)return 3;
    reset(100,1);elapsed=actual_preallocation_path(invalid);
    if(elapsed!=0 || waits!=0 || tick_reads!=0 || gestalt_calls!=0)return 4;
    reset(100,1);gestalt_physical=0x04000000;elapsed=actual_preallocation_path(valid);
    if(elapsed!=0 || waits!=0 || tick_reads!=0 || gestalt_calls!=1)return 5;
    reset(UINT32_MAX-99,1);elapsed=actual_preallocation_path(valid);
    if(elapsed!=300 || waits!=300 || bad_args || gestalt_calls!=1)return 6;
    return 0;
}
'''

    def compile_and_run(self,source):
        with tempfile.TemporaryDirectory(prefix='ram-staging-host-') as directory:
            root=Path(directory).resolve();c=root/'shim.c';binary=root/'shim'
            c.write_text(source)
            subprocess.run([self.compiler,'-std=c99','-Wall','-Wextra','-Werror',str(c),'-o',str(binary)],
                           check=True,capture_output=True,text=True,timeout=15)
            return subprocess.run([str(binary)],capture_output=True,text=True,timeout=5).returncode

    def test_actual_helper_and_preallocation_path_normal_wrap_overshoot_and_invalid_input(self):
        self.assertEqual(self.compile_and_run(self.shim()),0)

    def test_mutants_constant_elapsed_zero_sleep_and_bypassed_input_guard_are_detected(self):
        mutants=(self.shim(mutate_helper=lambda value:value.replace('return elapsed;','return 300;')),
                 self.shim(mutate_helper=lambda value:value.replace('&event, 1, NULL','&event, 0, NULL')),
                 self.shim(mutate_path=lambda value:value.replace('if (!parse_input(', 'if (parse_input(')))
        for source in mutants:
            with self.subTest(mutant=source):self.assertNotEqual(self.compile_and_run(source),0)


if __name__ == "__main__":
    unittest.main()
