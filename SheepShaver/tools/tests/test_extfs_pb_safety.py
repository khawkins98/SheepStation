"""Run the actual ExtFS handlers against short parameter blocks and >2 GiB host files.

The shipped handlers are cut out of shared/extfs.cpp, substituted into
extfs_pb_safety_fixture.cpp, and linked with the real macOS Finder-info backend,
so Finder-info writes land in real xattrs on an owned APFS scratch directory.
The large-file cases use sparse 2.5 GiB and 5 GiB files (no data blocks are
written).  Guest memory is one flat array: VM page rules are covered elsewhere
(test_hle_guest_span.py), not here.
"""
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
TOOLS = Path(__file__).resolve().parents[1]

# Handlers and helpers taken verbatim from shared/extfs.cpp, in source order.
FUNCTIONS = (
    'static void cstr2pstr(',
    'static int16 errno2oserr(',
    'static inline void extfs_handle_bump_gen(',
    'static uint32 extfs_handle_alloc(',
    'static int extfs_handle_lookup(',
    'static bool extfs_handle_close(',
    'static void extfs_handle_table_reset(',
    'static bool extfs_write_bytes(',
    'static bool extfs_put_guest_name(',
    'static bool extfs_finfo_blocks_ok(',
    'static uint32 find_fcb(',
    'static int16 fs_get_vol_parms(',
    'static int16 fs_get_vol(',
    'static int16 fs_get_file_info(',
    'static int16 fs_set_file_info(',
    'static int16 fs_get_cat_info(',
    'static int16 fs_open(',
    'static int16 fs_get_eof(',
    'static int16 fs_set_eof(',
    'static int16 fs_get_fpos(',
    'static int16 fs_set_fpos(',
    'static ssize_t extfs_iobuf_io(',
    'static int16 fs_read(',
    'static int16 fs_write(',
)
# Size-limit helpers are optional so the same fixture also runs (and fails) on
# a tree that predates them.
OPTIONAL_HELPER = re.compile(r'^static [^\n;{(]*\bextfs_size_\w+\([^\n;]*\)\n\{', re.M)


def block(source, start):
    opening = source.index('{', start)
    depth, end = 1, opening + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return end


def extract(source):
    chunks = []
    for signature in FUNCTIONS:
        start = source.index(signature)
        chunks.append((start, source[start:block(source, start)]))
    for m in OPTIONAL_HELPER.finditer(source):
        chunks.append((m.start(), source[m.start():block(source, m.start())]))
    guard = source.index('struct ExtfsVmHoldGuard {')
    chunks.append((guard, source[guard:block(source, guard)] + ';'))
    chunks.sort()
    bodies = '\n\n'.join(text for _, text in chunks)

    def region(first, last):
        a = source.index(first)
        return source[a:source.index(last, a) + len(last)]
    state = '\n'.join((
        region('const uint32 ROOT_ID', ';'),
        region('const uint32 ROOT_PARENT_ID', ';'),
        region('const int AL_BLK_SIZE', ';'),
        region('const int CLUMP_SIZE', ';'),
        region('enum {\n\tfsCommProcStub', '};'),
        'static uint32 fs_data = 0;',
        region('struct FSItem {', '};'),
        region('static constexpr uint32 EXTFS_MAX_OPEN_HANDLES', 'static ExtFSHandleSlot g_extfs_handles[EXTFS_MAX_OPEN_HANDLES] = {};'),
    ))
    return state, bodies


def signature_args(source):
    """Fill the call sites so they match this tree's handler signatures."""
    def params(name):
        start = source.index(f'static int16 {name}(')
        return source[start:source.index(')', start)]
    hfs_arg = 'true, ' if 'bool hfs' in params('fs_get_file_info') else ''
    assert ('bool hfs' in params('fs_set_file_info')) == bool(hfs_arg), 'get/set file info disagree'
    getvol_arg = ', false' if 'bool hfs' in params('fs_get_vol') else ''
    return hfs_arg, getvol_arg


@unittest.skipUnless(sys.platform == 'darwin', 'UNMEASURED: requires macOS and APFS')
class ExtFSParamBlockSafetyTest(unittest.TestCase):
    source_path = ROOT / 'SheepShaver/src/extfs.cpp'

    @classmethod
    def setUpClass(cls):
        scratch = tempfile.TemporaryDirectory(prefix='extfs-pb-safety-')
        cls.addClassCleanup(scratch.cleanup)
        cls.scratch = Path(scratch.name)
        source = cls.source_path.read_text()
        state, bodies = extract(source)
        hfs_arg, getvol_arg = signature_args(source)
        fixture = (TOOLS / 'tests/extfs_pb_safety_fixture.cpp').read_text()
        fixture = (fixture.replace('@STATE@', state).replace('@BODIES@', bodies)
                   .replace('@HFS_ARG@', hfs_arg).replace('@GETVOL_ARG@', getvol_arg))
        cpp = cls.scratch / 'fixture.cpp'
        cpp.write_text(fixture)
        cls.binary = cls.scratch / 'fixture'
        compiled = subprocess.run(
            ['c++', '-std=c++17', '-Wall', '-Wextra', '-Wno-unused-function',
             '-Wno-deprecated-declarations',  # the shipped backend calls syscall(2)
             '-I', str(TOOLS / 'extfs-metadata-fixture'), '-I', str(ROOT / 'SheepShaver/src/include'),
             '-I', str(ROOT / 'SheepShaver/src/include'),
             str(cpp), str(ROOT / 'SheepShaver/src/MacOSX/extfs_macosx.cpp'),
             '-framework', 'CoreFoundation', '-o', str(cls.binary)],
            capture_output=True, text=True, timeout=180)
        if compiled.returncode:
            raise AssertionError(compiled.stdout + compiled.stderr)

    def run_cases(self, which):
        root = self.scratch / which
        root.mkdir()
        result = subprocess.run([str(self.binary), str(root), which],
                                capture_output=True, text=True, timeout=120)
        if result.returncode == 77:
            self.skipTest(result.stdout.strip())
        cases = dict(re.findall(r'^CASE (\S+) (PASS|FAIL)', result.stdout, re.M))
        failed = [line for line in result.stdout.splitlines() if ' FAIL' in line]
        self.assertEqual(result.returncode, 0, '\n'.join(failed) + result.stderr)
        return cases

    def test_parameter_blocks(self):
        cases = self.run_cases('pb')
        for name in ('setfinfo-ignores-bytes-84-99', 'setfinfo-still-sets-finfo',
                     'getfinfo-80-byte-block-canary', 'getfinfo-fills-hfileparam',
                     'getfinfo-index0-keeps-input-name', 'getfinfo-indexed-returns-name',
                     'getcatinfo-index0-keeps-input-name', 'getcatinfo-dirindex-minus1-returns-name',
                     'getcatinfo-indexed-returns-name', 'getvol-50-byte-block-canary',
                     'getvolparms-reqcount-1-writes-1-byte', 'getvolparms-reqcount-7-prefix',
                     'getvolparms-full', 'getvolparms-null-buffer',
                     'small-open-curperm-readwrite', 'small-read-leof', 'small-write-append',
                     'small-seteof', 'small-setfpos-leof'):
            self.assertEqual(cases.get(name), 'PASS', name)

    def test_large_host_files(self):
        cases = self.run_cases('large')
        for leaf in ('big2g5', 'big5g'):
            for name in ('getfinfo-clamped-size', 'getfinfo-locked', 'getcatinfo-clamped-size',
                         'open-rdwr-refused', 'open-wr-refused', 'open-curperm-readonly',
                         'geteof-clamped', 'seteof-refused', 'setfpos-leof-0',
                         'setfpos-leof-minus16', 'setfpos-past-eof', 'setfpos-start-past-eof',
                         'read-leof-stops-at-eof', 'read-start-crossing-eof', 'read-zero-count-past-eof',
                         'read-inside-eof',
                         'write-refused', 'grown-seteof-refused', 'grown-write-refused'):
                self.assertEqual(cases.get(f'{leaf}-{name}'), 'PASS', f'{leaf}-{name}')
        for name in ('ordinary-seteof-2g-refused', 'ordinary-seteof-over-limit-refused',
                     'ordinary-write-start-2g-refused', 'ordinary-write-cross-limit-refused',
                     'near-limit-write-leof-refused', 'near-limit-write-at-limit-ok',
                     'rsrc5g-getfinfo-clamped', 'rsrc5g-getcatinfo-clamped'):
            self.assertEqual(cases.get(name), 'PASS', name)


if __name__ == '__main__':
    unittest.main()
