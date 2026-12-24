"""Unit tests for tools/check_rust_lease_isolation.py (the #2739 isolation lint)."""
import contextlib
import io
import sys
from unittest.mock import patch
import tempfile
import textwrap
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import check_rust_lease_isolation as lint  # noqa: E402

WORKER = textwrap.dedent('''
    #[cfg(test)]
    mod tests {
        #[test]
        fn wrapped() {
            crate::manifest_store::test_run_isolated_fork_control(
                "store::tests::wrapped_isolated_worker",
            );
        }
        #[test]
        #[ignore = "isolated"]
        fn wrapped_isolated_worker() {
            let lease = TransitionLease::acquire(&d).unwrap();
            drop(lease);
            TransitionLease::acquire(&d).unwrap();
            crate::manifest_store::test_fork_control_complete();
        }
    }
''')


class LintCase(unittest.TestCase):
    def run_lint(self, files: dict[str, str], allow: str = "") -> list[str]:
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "src"
            src.mkdir()
            for name, body in files.items():
                (src / name).write_text(body)
            allowlist = Path(tmp) / "allow.tsv"
            allowlist.write_text(allow)
            return lint.check(src, allowlist)

    def test_shell_cannot_borrow_a_core_exception(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            shell = repo / "SheepStation/src-tauri/src"
            core = repo / "SheepStation/core/src"
            for root in (shell, core):
                root.mkdir(parents=True)
                (root / "lib.rs").write_text(
                    "#[test] fn once() { TransitionLease::acquire(&d).unwrap(); }")
            (shell / "main.rs").touch()
            allow = repo / "allow.tsv"
            allow.write_text("lib.rs\tonce\t1\tcore negative control\n")
            errors = io.StringIO()
            with patch.object(lint, "REPO", repo), patch.object(lint, "SOURCE", core), \
                    contextlib.redirect_stderr(errors):
                self.assertEqual(lint.main(["--allowlist", str(allow)]), 1)
            self.assertIn("shell/lib.rs", errors.getvalue())

    def test_isolated_worker_and_wrapper_pass(self):
        self.assertEqual(self.run_lint({"store.rs": WORKER}), [])

    def test_bare_lease_test_fails_with_the_remedy(self):
        errors = self.run_lint({"store.rs": textwrap.dedent('''
            #[test]
            fn reacquires() {
                let a = TransitionLease::acquire(&d).unwrap();
                drop(a);
                TransitionLease::acquire(&d).unwrap();
            }
        ''')})
        self.assertEqual(len(errors), 1)
        self.assertIn("reacquires", errors[0])
        self.assertIn("2 acquirer site(s)", errors[0])
        self.assertIn("test_run_isolated_fork_control", errors[0])

    def test_tests_without_a_transition_lease_are_out_of_scope(self):
        # CommitLock/LocalStorageGuard release with LOCK_UN; alone they are not close-only.
        self.assertEqual(self.run_lint({"store.rs": textwrap.dedent('''
            #[test]
            fn local_only() { LocalStorageGuard::acquire(&d).unwrap(); }
        ''')}), [])

    def test_a_brace_in_a_string_does_not_end_the_body_early(self):
        # nvram_ownership.rs has b"{partial"; a naive brace counter mis-scoped the next test.
        errors = self.run_lint({"store.rs": textwrap.dedent('''
            #[test]
            fn writes_partial() { std::fs::write(&p, b"{partial").unwrap(); }
            #[test]
            fn after() { TransitionLease::acquire(&d).unwrap(); }
        ''')})
        self.assertEqual(len(errors), 1)
        self.assertIn("after", errors[0])

    def test_comments_and_strings_are_not_sites(self):
        self.assertEqual(self.run_lint({"store.rs": textwrap.dedent('''
            #[test]
            fn mentions() {
                // TransitionLease::acquire(&d) is described here only
                let s = "TransitionLease::acquire(";
                /* TransitionLease::acquire( */
                let c = '{';
            }
        ''')}), [])

    def test_allowlist_requires_exact_site_count_and_reason(self):
        body = {"store.rs": "#[test]\nfn once() { TransitionLease::acquire(&d).unwrap(); }\n"}
        reason = "single acquire on a fresh private inode, never reacquired"
        self.assertEqual(self.run_lint(body, f"store.rs\tonce\t1\t{reason}\n"), [])
        changed = self.run_lint(body, f"store.rs\tonce\t2\t{reason}\n")
        self.assertTrue(any("Re-triage" in e for e in changed), changed)
        short = self.run_lint(body, "store.rs\tonce\t1\tok\n")
        self.assertTrue(any("reason" in e for e in short), short)

    def test_stale_allowlist_entry_fails(self):
        errors = self.run_lint({"store.rs": WORKER},
                               "store.rs\tgone\t1\tthis test no longer exists at all\n")
        self.assertEqual(len(errors), 1)
        self.assertIn("stale entry", errors[0])

    def test_wrapper_must_name_an_ignored_completing_worker(self):
        missing = self.run_lint({"store.rs": WORKER.replace(
            '"store::tests::wrapped_isolated_worker"', '"store::tests::nope"')})
        self.assertTrue(any("does not exist" in e for e in missing), missing)
        not_ignored = self.run_lint({"store.rs": WORKER.replace('#[ignore = "isolated"]', "")})
        self.assertTrue(any("not an #[ignore]d worker" in e for e in not_ignored), not_ignored)
        no_complete = self.run_lint({"store.rs": WORKER.replace(
            "crate::manifest_store::test_fork_control_complete();", "")})
        self.assertTrue(any("not an #[ignore]d worker" in e for e in no_complete), no_complete)

    def test_ignored_child_probe_is_not_a_parallel_test(self):
        self.assertEqual(self.run_lint({"store.rs": textwrap.dedent('''
            #[test]
            #[ignore = "child"]
            fn child() { TransitionLease::acquire(&d).unwrap(); }
        ''')}), [])

    def test_the_real_tree_passes(self):
        # The committed SheepStation tests and allowlist satisfy the rule.
        self.assertEqual(lint.check(), [])


if __name__ == "__main__":
    unittest.main()
