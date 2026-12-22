"""Execute actual absolute USB refresh and ADB observer bodies, with original controls.

The pinned pre-change refresh is a differential oracle, not an alternate production
implementation. Boundary stubs do not establish real guest reachability or lock cost.
"""
from pathlib import Path
import subprocess
import hashlib
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
ORIGINAL_SHA256 = '50660a176332150f1e212f7e4c610b0d36f3354458f2bdba6eaa8ea0ebe4a5cd'
MAIN_PATH = 'SheepShaver/src/Unix/newworld_bus_wiring.cpp'


def function(source, signature):
    start = source.index(signature + '\n{')
    end = source.index('\n}', start) + 2
    return source[start:end]


class UsbAbsoluteObservationTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.main = (ROOT / MAIN_PATH).read_text()
        adb = (ROOT / 'SheepShaver/src/adb.cpp').read_text()
        signature = 'static bool usb_host_mouse_refresh_absolute(UsbHostMouseRoute *r)'
        cls.body = function(cls.main, signature)
        cdm_start = cls.main.index('static bool usb_host_mouse_guest_cursor_visible(void)')
        cdm_end = cls.main.index('\nstruct UsbGuestPointerPoll {', cdm_start)
        cdm_helpers = cls.main[cdm_start:cdm_end]
        start = cls.main.index('struct UsbHostMouseRoute {')
        route = cls.main[start:cls.main.index('\n};', start) + 3]
        cls.fixture = (ROOT / 'SheepShaver/tools/tests/usb_absolute_observation_fixture.cpp').read_text()
        original = function(cls.fixture, 'static bool original_refresh(UsbHostMouseRoute *r)')
        original = original.replace('original_refresh(', 'usb_host_mouse_refresh_absolute(', 1)
        assert hashlib.sha256(original.encode()).hexdigest() == ORIGINAL_SHA256
        for marker, value in {
            '@ROUTE@': route,
            '@CDM_HELPERS@': cdm_helpers,
            '@OBSERVER@': function(adb, 'void ADBObserveGuestCursor(int cursor_x, int cursor_y)'),
            '@GETTER@': function(adb, 'bool ADBGetGuestCursor(int *cursor_x, int *cursor_y, uint32 *seq)'),
        }.items():
            cls.fixture = cls.fixture.replace(marker, value)

    def run_body(self, body):
        with tempfile.TemporaryDirectory(prefix='usb-absolute-observation-') as directory:
            cpp = Path(directory) / 'fixture.cpp'
            binary = Path(directory) / 'fixture'
            cpp.write_text(self.fixture.replace('@CANDIDATE@', body))
            compiled = subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror',
                            '-include', 'initializer_list', '-I', str(ROOT / 'SheepShaver/src/include'),
                            str(cpp), '-o', str(binary)], capture_output=True, text=True, timeout=120)
            self.assertEqual(compiled.returncode, 0, compiled.stdout + compiled.stderr)
            return subprocess.run([str(binary)], capture_output=True, text=True, timeout=30)

    def test_production_body_and_original_behavior(self):
        result = self.run_body(self.body)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('PASS: 26 cases', result.stdout)
        print(result.stdout.strip())

    def test_missing_publication_control_fails(self):
        result = self.run_body(self.body.replace('\tADBObserveGuestCursor(guest_x, guest_y);\n', ''))
        self.assertNotEqual(result.returncode, 0)

    def test_same_position_starvation_control_fails(self):
        body = self.body.replace('\tADBObserveGuestCursor(guest_x, guest_y);\n', '')
        body = body.replace('\tr->guest_x = guest_x;',
                            '\tADBObserveGuestCursor(guest_x, guest_y);\n\tr->guest_x = guest_x;')
        self.assertNotEqual(self.run_body(body).returncode, 0)

    def test_unavailable_origin_publication_control_fails(self):
        unavailable = '\tif (raw_mouse == 0xffffffffu) {\n'
        self.assertIn(unavailable, self.body)
        body = self.body.replace(unavailable, unavailable + '\t\tADBObserveGuestCursor(0, 0);\n', 1)
        self.assertNotEqual(self.run_body(body).returncode, 0)


if __name__ == '__main__':
    unittest.main()
