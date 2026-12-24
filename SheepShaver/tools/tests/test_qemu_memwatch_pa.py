#!/usr/bin/env python3
"""Host control/format tests; no QEMU guest or physical-mapping proof."""
import importlib.util
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest

HERE = Path(__file__).resolve().parents[1]


class MemwatchPATest(unittest.TestCase):
    def run_c_fixture(self, *args):
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / 'memwatch-pa-test'
            flags = shlex.split(subprocess.check_output(
                ['pkg-config', '--cflags', '--libs', 'glib-2.0'], text=True, timeout=60))
            subprocess.run(['cc', '-std=c99', '-Wall', '-Wextra', '-Werror',
                            '-I/opt/homebrew/include', str(HERE / 'tests/qemu-memwatch-pa-test.c'),
                            *flags, '-o', str(binary)], check=True, timeout=120)
            subprocess.run([str(binary), *args], check=True, timeout=30)

    def test_actual_c_fixture(self):
        self.run_c_fixture()

    def test_supported_width_values_and_pa(self):
        self.run_c_fixture('--widths')

    def test_actual_c_operation_qualifier(self):
        self.run_c_fixture('--qualifier')

    def test_legacy_consumer_accepts_but_discards_pa(self):
        spec = importlib.util.spec_from_file_location('capture', HERE / 'qemu_oracle/ss-tracedb-capture-qemu.py')
        capture = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(capture)
        for suffix in ('', ' vcpu=0 pa=<unavailable>',
                       ' vcpu=0 pa=0x0000000000000000 io=0',
                       ' vcpu=0 pa=0xffffffffffffffff io=1'):
            with self.subTest(suffix=suffix), tempfile.TemporaryDirectory() as tmp:
                log = Path(tmp) / 'qemu.log'
                log.write_text('[MEMWATCH] #9 st pc=0x68061474 addr=0x00000f20 '
                               'val=0x00000000ffc2d738 sz=4' + suffix + '\n')
                self.assertEqual(capture.parse_memwatch([str(log)]),
                                 [(0x68061474, 0xf20, 0xffc2d738, 4)])


if __name__ == '__main__':
    unittest.main()
