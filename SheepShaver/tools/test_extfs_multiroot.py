"""Static and cross-layer contract tests for multi-root live ExtFS mounts."""

from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[2]


class ExtFSMultiRootContractTest(unittest.TestCase):
    def test_rpc_method_ids_match_across_c_and_rust(self):
        rpc_h = (ROOT / 'SheepShaver/src/Unix/rpc.h').read_text(encoding='utf-8')
        rpc_srv = (ROOT / 'SheepShaver/src/Unix/rpc_server.cpp').read_text(encoding='utf-8')
        rpc_rs = (ROOT / 'SheepStation/src-tauri/src/rpc_client.rs').read_text(encoding='utf-8')

        expected = {
            'RPC_METHOD_EXTFS_LIST_ROOTS': ('METHOD_EXTFS_LIST_ROOTS', 'ns_rpc_handle_extfs_list_roots', 71),
            'RPC_METHOD_EXTFS_ADD_ROOT': ('METHOD_EXTFS_ADD_ROOT', 'ns_rpc_handle_extfs_add_root', 72),
            'RPC_METHOD_EXTFS_REMOVE_ROOT': ('METHOD_EXTFS_REMOVE_ROOT', 'ns_rpc_handle_extfs_remove_root', 73),
        }
        for c_enum, (rs_const, srv_handler, num) in expected.items():
            self.assertRegex(
                rpc_h,
                rf'\b{re.escape(c_enum)}\s*=\s*{num}\b',
                f'{c_enum} = {num} missing in SheepShaver/src/Unix/rpc.h',
            )
            self.assertRegex(
                rpc_rs,
                rf'\bpub const {re.escape(rs_const)}:\s*i32\s*=\s*{num}\b',
                f'{rs_const} = {num} missing in rpc_client.rs',
            )
            self.assertIn(srv_handler, rpc_srv)
            self.assertIn(c_enum, rpc_srv)

    def test_prefs_item_extfs_root_is_repeatable_string(self):
        prefs_items = (ROOT / 'SheepShaver/src/prefs_items.cpp').read_text(encoding='utf-8')
        self.assertRegex(
            prefs_items,
            r'\{\s*"extfs_root"\s*,\s*TYPE_STRING\s*,\s*true\b',
        )

    def test_rust_full_state_bug_report_and_commands_wired(self):
        full_state = (ROOT / 'SheepStation/src-tauri/src/full_state.rs').read_text(encoding='utf-8')
        bug_report = (ROOT / 'SheepStation/src-tauri/src/bug_report.rs').read_text(encoding='utf-8')
        main_rs = (ROOT / 'SheepStation/src-tauri/src/main.rs').read_text(encoding='utf-8')

        self.assertIn('"extfs_root"', full_state)
        self.assertIn('"extfs_root"', bug_report)
        self.assertIn('extfs_root_spec_path', bug_report)
        for cmd in (
            'list_shared_folder_roots',
            'add_shared_folder_root',
            'remove_shared_folder_root',
        ):
            self.assertRegex(main_rs, rf'\bfn {cmd}\b')
            self.assertIn(cmd, main_rs.split('generate_handler![', 1)[1])

    def test_provenance_comments_and_mutex_in_extfs_cpp(self):
        extfs_cpp = (ROOT / 'SheepShaver/src/extfs.cpp').read_text(encoding='latin-1')
        self.assertIn('g_extfs_mutex', extfs_cpp)
        self.assertIn('VirtualBuddy', extfs_cpp)
        self.assertIn('ff855c2808', extfs_cpp)
        self.assertIn('kanjitalk755/macemu#330', extfs_cpp)


if __name__ == '__main__':
    unittest.main()
