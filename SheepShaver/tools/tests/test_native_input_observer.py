"""Execute extracted observer bodies with stub events/transport, not live SDL input."""

import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]


def function(source, signature):
    start = source.index(signature)
    return source[start:source.index('\n}', start) + 2]


def structure(source, signature):
    start = source.index(signature)
    return source[start:source.index('\n};', start) + 3]


class NativeInputObserverTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.sdl = (ROOT / 'SheepShaver/src/SDL/video_sdl3.cpp').read_text()
        cls.main = (ROOT / 'SheepShaver/src/Unix/newworld_bus_wiring.cpp').read_text()
        fixture = (ROOT / 'SheepShaver/tools/tests/native_input_observer_fixture.cpp').read_text()
        start = cls.sdl.index('static bool host_input_trace = false;')
        end = cls.sdl.index('// Mutex to protect SDL events', start)
        structures = '\n'.join(structure(cls.main, name) for name in (
            'struct UsbHostMouseRoute {', 'struct UsbHostMouseButtonTrace {', 'struct UsbHostMouseCall {'))
        bodies = '\n'.join(function(cls.main, name) for name in (
            'static unsigned usb_host_mouse_button_trace_take(void)',
            'static bool usb_host_mouse_guest_cursor_visible(void)',
            'static bool usb_host_mouse_cdm_active_locked(',
            'static void usb_host_mouse_locked(void *opaque)',
            'static void usb_host_mouse_button(void *opaque, int button, bool down)'))
        fixture = fixture.replace('@SDL_OBSERVER@', cls.sdl[start:end])
        fixture = fixture.replace('@USB_STRUCTURES@', structures).replace('@USB_OBSERVER@', bodies)
        cls.directory = tempfile.TemporaryDirectory(prefix='native-input-observer-')
        cls.addClassCleanup(cls.directory.cleanup)
        cpp = Path(cls.directory.name) / 'fixture.cpp'
        cls.binary = Path(cls.directory.name) / 'fixture'
        cpp.write_text(fixture)
        compiled = subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror',
                        '-I', str(ROOT / 'SheepShaver/src/include'),
                        str(cpp), '-o', str(cls.binary)],
                       capture_output=True, text=True, timeout=120)
        if compiled.returncode:
            raise AssertionError(compiled.stdout + compiled.stderr)

    def run_case(self, mode):
        env = dict(os.environ)
        env.pop('NS_HOST_INPUT_TRACE', None)
        result = subprocess.run([str(self.binary), mode], env=env,
                                capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return result.stderr

    def test_disabled_has_no_receipts_or_observer_cursor_reads_and_keeps_delivery(self):
        self.assertEqual(self.run_case('disabled'), '')

    def test_caps_and_source_filtering_do_not_cap_usb_dispatch(self):
        output = self.run_case('caps')
        for marker, count in (('[HOST-POINTER-MOTION]', 64), ('[HOST-POINTER-BUTTON]', 16),
                              ('[HOST-POINTER] truncated', 1), ('[USB-HOST-BUTTON] lane_seq=', 16),
                              ('[USB-HOST-BUTTON] truncated', 1)):
            self.assertEqual(output.count(marker), count)
        self.assertIn('last_native_seq=70 last_motion_logged=0', output)
        self.assertIn('guest_valid=0 guest_seq=0', output)

    def test_button_coordinates_and_stale_motion_are_distinct(self):
        output = self.run_case('button-mismatch')
        self.assertIn('raw=(901.000,902.000)', output)
        self.assertIn('same_source_mode=0', output)
        self.assertIn('last_value=(201,202)', output)
        self.assertIn('guest_valid=1 guest_seq=7 guest=(301,302) guest_age=unmeasured', output)

    def test_button_without_motion_or_cursor_does_not_invent_an_origin(self):
        output = self.run_case('button-unobserved')
        self.assertIn('handoff_selected=0 last_native_seq=0', output)
        self.assertIn('motion_age_valid=0', output)
        self.assertIn('last_handoff=unobserved', output)
        self.assertIn('guest_valid=0 guest_seq=0', output)

    def test_usb_fresh_correction_is_copied_after_refresh(self):
        output = self.run_case('usb-fresh')
        self.assertIn('snapshot_valid=1', output)
        self.assertIn('target_valid=1 target=(201,202) guest_valid=1 guest=(301,302) guest_refreshed=1', output)
        self.assertIn('pending_motion=(9,8) correction_pending=1 pending_kind=absolute-correction', output)

    def test_usb_cached_cursor_is_not_called_fresh(self):
        output = self.run_case('usb-stale')
        self.assertIn('guest_valid=1 guest=(301,302) guest_refreshed=0', output)
        self.assertIn('correction_pending=-1 pending_kind=unclassified', output)

    def test_usb_invalid_snapshots_remain_explicit(self):
        for mode, status in (('usb-lock-failed', 'lock_acquired=0 fallback=0'),
                             ('usb-fallback', 'lock_acquired=1 fallback=1')):
            with self.subTest(mode=mode):
                output = self.run_case(mode)
                self.assertIn(status + ' snapshot_valid=0', output)
                self.assertIn('correction_pending=-1 pending_kind=unmeasured', output)

    def test_source_invariant_no_added_refresh_or_print_under_region_lock(self):
        callback = function(self.main, 'static void usb_host_mouse_locked(void *opaque)')
        button = callback[callback.index('if (c->op == USB_HOST_BUTTON)'):callback.index('if (!c->relative)')]
        self.assertEqual(button.count('usb_host_mouse_refresh_absolute(r)'), 1)
        self.assertNotIn('fprintf(', callback)
        self.assertNotIn('ADBGetGuestCursor(', callback)
        observer = function(self.sdl, 'static void host_pointer_trace_button(')
        self.assertNotIn('SDLVideoConvertHostPointToGuest(', observer)
        self.assertNotIn('ns_m18_bootstate_read32(', observer)


if __name__ == '__main__':
    unittest.main()
