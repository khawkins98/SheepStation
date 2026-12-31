"""Contracts for live Seamless / Coherence toggle, NSStatusItem dot, and RPC wiring."""

from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[3]
RPC_H = ROOT / 'SheepShaver/src/Unix/rpc.h'
RPC_SERVER = ROOT / 'SheepShaver/src/Unix/rpc_server.cpp'
RPC_CLIENT = ROOT / 'SheepStation/core/src/rpc_client.rs'
UTILS_H = ROOT / 'SheepShaver/src/MacOSX/utils_macosx.h'
UTILS_MM = ROOT / 'SheepShaver/src/MacOSX/utils_macosx.mm'
VIDEO_SDL3 = ROOT / 'SheepShaver/src/SDL/video_sdl3.cpp'
MAIN_RS = ROOT / 'SheepStation/src-tauri/src/main.rs'
VM_RS = ROOT / 'SheepStation/core/src/vm.rs'
FULL_STATE_RS = ROOT / 'SheepStation/core/src/full_state.rs'


class TestSeamlessLiveToggleContracts(unittest.TestCase):
    def test_rpc_method_ids_match_across_c_and_rust(self):
        rpc_h = RPC_H.read_text()
        rpc_srv = RPC_SERVER.read_text()
        rpc_cli = RPC_CLIENT.read_text()

        self.assertRegex(rpc_h, r'RPC_METHOD_SET_SEAMLESS\s*=\s*67')
        self.assertRegex(rpc_h, r'RPC_METHOD_GET_SEAMLESS\s*=\s*68')
        self.assertRegex(rpc_cli, r'pub const METHOD_SET_SEAMLESS:\s*i32\s*=\s*67;')
        self.assertRegex(rpc_cli, r'pub const METHOD_GET_SEAMLESS:\s*i32\s*=\s*68;')
        self.assertIn('{ RPC_METHOD_SET_SEAMLESS,   ns_rpc_handle_set_seamless },', rpc_srv)
        self.assertIn('{ RPC_METHOD_GET_SEAMLESS,   ns_rpc_handle_get_seamless },', rpc_srv)

    def test_macos_chrome_and_status_item_contracts(self):
        utils_h = UTILS_H.read_text()
        utils_mm = UTILS_MM.read_text()

        self.assertIn('bool (*set_seamless)(bool enabled);', utils_h)
        self.assertIn('void ns_macosx_chrome_set_seamless(bool seamless);', utils_h)
        self.assertIn('void ns_macosx_seamless_status_item_set(', utils_h)

        # Toolbar must detach before removing borders and re-attach only when titled.
        # Seamless Mode stays in the View menu bar, not as an accidental SDL3 toolbar button.
        self.assertNotIn('SSToolbarSeamlessId', utils_mm)
        self.assertIn('_seamlessMenuItem', utils_mm)
        self.assertIn('SSSeamlessStatusBarController', utils_mm)
        self.assertIn('SSSeamlessDotView', utils_mm)
        self.assertIn('[_window setToolbar:nil]', utils_mm)
        self.assertIn('(([_window styleMask] & NSWindowStyleMaskTitled) != 0)', utils_mm)
        self.assertIn('ssSetContentLayersOpaque(cocoaWindow, NO)', utils_mm)
        self.assertIn('ssSetContentLayersOpaque(cocoaWindow, YES)', utils_mm)
        self.assertIn('ssUpdateSeamlessStatusBar(nil, NO, nil, NULL);', utils_mm)
        self.assertIn('@"view.seamless_entered"', utils_mm)
        self.assertIn('@"view.seamless_exited"', utils_mm)

    def test_video_sdl3_live_toggle_and_l5_handoff(self):
        src = VIDEO_SDL3.read_text()

        self.assertIn('static std::atomic<bool> s_seamless_enabled{false};', src)
        self.assertIn('bool SDLVideoGetSeamless(void)', src)
        self.assertIn('bool SDLVideoSetSeamless(int want)', src)

        # Toolbar detach runs before SDL_SetWindowBordered(false) inside enter branch.
        enter_start = src.index('bool SDLVideoSetSeamless(int want)')
        enter_body = src[enter_start:]
        detach_pos = enter_body.index('ns_macosx_chrome_set_seamless(true);')
        borderless_pos = enter_body.index('SDL_SetWindowBordered(sdl_window, false);')
        self.assertLess(detach_pos, borderless_pos)

        # Toolbar reattach runs after SDL_SetWindowBordered(true) inside exit branch.
        exit_pos = enter_body.index('SDL_SetWindowBordered(sdl_window, true);')
        reattach_pos = enter_body.index('ns_macosx_chrome_set_seamless(false);')
        self.assertLess(exit_pos, reattach_pos)

        # Window destruction and video shutdown always tear down the status bar item.
        self.assertIn('ns_macosx_seamless_status_item_set(NULL, false, NULL, NULL);', src)
        self.assertRegex(src, r'static void destroy_window_on_main[\s\S]*?ns_macosx_seamless_status_item_set\(NULL, false, NULL, NULL\)')
        self.assertRegex(src, r'static void shutdown_sdl_video[\s\S]*?ns_macosx_seamless_status_item_set\(NULL, false, NULL, NULL\)')

        # Non-macOS fallback branch keeps clean bool stubs.
        self.assertIn('#else\n\t(void)want;\n\treturn false;\n#endif', src)

    def test_sheepstation_config_and_command_wiring(self):
        main_rs = MAIN_RS.read_text()
        vm_rs = VM_RS.read_text()
        full_state_rs = FULL_STATE_RS.read_text()

        self.assertIn('pub seamless: bool,', vm_rs)
        self.assertIn('vm.seamless = pf.get_bool("seamless").unwrap_or(false);', vm_rs)
        self.assertIn('"seamless",', full_state_rs)
        self.assertIn('fn set_vm_seamless(', main_rs)
        self.assertIn('fn get_vm_seamless(', main_rs)
        self.assertIn('MenuItemBuilder::with_id("view.seamless", "Seamless Mode")', main_rs)
        self.assertIn('if key == "seamless"', main_rs)


if __name__ == '__main__':
    unittest.main()
