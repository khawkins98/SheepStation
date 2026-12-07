"""The developer dumps-root resolver (#3646): order, default creation, doctor, and the guard.

Hermetic: every test runs under a temporary HOME with NS_DUMPS_DIR cleared, so nothing here
reads or writes the maintainer's real dumps folder or ~/.config/sheep/assets.toml.

What this does NOT establish: that every historical comment citation still points at a folder
that exists. The guard only proves no tracked code outside the explicit allowlist names the old
maintainer path, and that allowlisted files do not gain new occurrences.
"""
from __future__ import annotations

import fnmatch
import importlib.machinery
import importlib.util
import inspect
import os
import re
import stat
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

TOOLS = Path(__file__).resolve().parent
REPO = TOOLS.parent.parent
if str(TOOLS) not in sys.path:
    sys.path.insert(0, str(TOOLS))
from sheeplib import assets as assets_mod  # noqa: E402
from sheeplib import dumps  # noqa: E402
from sheeplib import preflight  # noqa: E402

# Built from parts so this file is not itself a hit for the guard below.
OLD_ROOT = "/Users/Shared/" + "macemu/dumps"
# A path assembled from the parent and a "dumps" segment, e.g. Path(<parent>) / "dumps" or
# os.path.join(<parent>, "dumps"). Also built from parts, so neither the pattern source nor the
# samples in test_split_form_is_caught match it.
_PARENT = "/Users/Shared/" + "macemu"
SPLIT_FORM = re.compile("Shared/" + "macemu" + r"""['"]\s*\)?\s*(?:/|\+|,)\s*['"]/?dumps\b""")


class HermeticHome(unittest.TestCase):
    def setUp(self):
        self._td = tempfile.TemporaryDirectory()
        self.home = Path(self._td.name).resolve()
        env = {k: v for k, v in os.environ.items() if k != dumps.ENV_VAR}
        env["HOME"] = str(self.home)
        self._env = mock.patch.dict(os.environ, env, clear=True)
        self._env.start()

    def tearDown(self):
        self._env.stop()
        self._td.cleanup()

    def write_config(self, text: str) -> Path:
        cfg = self.home / ".config" / "sheep" / "assets.toml"
        cfg.parent.mkdir(parents=True, exist_ok=True)
        cfg.write_text(text)
        return cfg


class ResolverOrder(HermeticHome):
    def test_default_is_per_user_application_support(self):
        res = dumps.resolve()
        self.assertEqual(res.source, dumps.SOURCE_DEFAULT)
        self.assertEqual(res.path, self.home / "Library" / "Application Support" /
                         "SheepStation-dev" / "dumps")

    def test_resolve_never_creates(self):
        res = dumps.resolve()
        dumps.dumps_root()
        self.assertFalse(res.path.exists())

    def test_default_created_on_demand(self):
        root = dumps.dumps_root(create=True)
        self.assertTrue(root.is_dir())
        self.assertTrue(str(root).startswith(str(self.home)))

    def test_config_key_beats_default(self):
        target = self.home / "cfg-dumps"
        cfg = self.write_config(f'[paths]\niso-922 = "/x.iso"\n\n[dirs]\ndumps = "{target}"\n')
        res = dumps.resolve()
        self.assertEqual((res.path, res.source), (target, dumps.SOURCE_CONFIG))
        self.assertIn(str(cfg), res.origin)

    def test_config_tilde_expands(self):
        self.write_config('[dirs]\ndumps = "~/evidence"\n')
        self.assertEqual(dumps.dumps_root(), self.home / "evidence")

    def test_config_without_dirs_table_falls_to_default(self):
        self.write_config('[paths]\niso-922 = "/x.iso"\n')
        self.assertEqual(dumps.resolve().source, dumps.SOURCE_DEFAULT)

    def test_env_beats_config(self):
        self.write_config(f'[dirs]\ndumps = "{self.home / "cfg"}"\n')
        os.environ[dumps.ENV_VAR] = str(self.home / "env")
        res = dumps.resolve()
        self.assertEqual((res.path, res.source), (self.home / "env", dumps.SOURCE_ENV))

    def test_blank_env_is_not_an_override(self):
        os.environ[dumps.ENV_VAR] = "  "
        self.assertEqual(dumps.resolve().source, dumps.SOURCE_DEFAULT)

    def test_malformed_config_is_an_error_not_a_fallback(self):
        self.write_config("[dirs\n")
        with self.assertRaises(dumps.DumpsConfigError):
            dumps.resolve()
        self.write_config("dirs = 3\n")
        with self.assertRaises(dumps.DumpsConfigError):
            dumps.resolve()
        self.write_config('[dirs]\ndumps = ""\n')
        with self.assertRaises(dumps.DumpsConfigError):
            dumps.resolve()

    def test_never_falls_back_to_shared(self):
        for setup in (lambda: None, lambda: self.write_config('[paths]\n')):
            setup()
            self.assertNotIn("/Users/Shared", str(dumps.dumps_root()))

    def test_config_file_is_the_asset_override_file(self):
        """One per-user config, not a parallel one: same path relative to HOME as assets.py."""
        # assets.USER_CONFIG_PATH was fixed at import under the real HOME; compare the
        # HOME-relative tail (.config/sheep/assets.toml).
        rel = assets_mod.USER_CONFIG_PATH.relative_to(assets_mod.USER_CONFIG_PATH.parents[2])
        self.assertEqual(dumps.user_config_path(), self.home / rel)


class ShellHelper(HermeticHome):
    SH = TOOLS / "ns-dumps-root.sh"

    def run_sh(self, *args):
        return subprocess.run(["bash", str(self.SH), *args], capture_output=True, text=True,
                              timeout=60, env=dict(os.environ))

    def test_shell_agrees_with_python_for_each_source(self):
        cases = [lambda: None,
                 lambda: self.write_config(f'[dirs]\ndumps = "{self.home / "c"}"\n'),
                 lambda: os.environ.__setitem__(dumps.ENV_VAR, str(self.home / "e"))]
        for setup in cases:
            setup()
            r = self.run_sh()
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(r.stdout.strip(), str(dumps.dumps_root()))

    def test_shell_env_tilde(self):
        os.environ[dumps.ENV_VAR] = "~/t"
        self.assertEqual(self.run_sh().stdout.strip(), str(self.home / "t"))

    def test_shell_python_parity_on_awkward_values(self):
        """Padding, blank, `~user` and trailing slashes normalise identically (#3646 review)."""
        user = Path(os.path.expanduser("~" + os.environ.get("USER", "root"))).name
        env_values = ["  " + str(self.home / "pad") + "  ", "   ", "", str(self.home / "slash") + "/",
                      "~/a/", f"~{user}/b"]
        for value in env_values:
            os.environ[dumps.ENV_VAR] = value
            r = self.run_sh("--source")
            self.assertEqual(r.returncode, 0, (value, r.stderr))
            res = dumps.resolve()
            self.assertEqual(r.stdout.rstrip("\n"), f"{res.path}\t{res.source}", repr(value))
            self.assertFalse(str(res.path).endswith("/"), repr(value))
            self.assertEqual(str(res.path), str(res.path).strip(), repr(value))
        os.environ.pop(dumps.ENV_VAR)
        for value in ["  ~/cfg/  ", str(self.home / "c2") + "/"]:
            self.write_config(f'[dirs]\ndumps = "{value}"\n')
            r = self.run_sh("--source")
            res = dumps.resolve()
            self.assertEqual(r.stdout.rstrip("\n"), f"{res.path}\t{res.source}", repr(value))
            self.assertEqual(res.source, dumps.SOURCE_CONFIG)
            self.assertFalse(str(res.path).endswith("/"), repr(value))

    def test_shell_create(self):
        r = self.run_sh("--create")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertTrue(Path(r.stdout.strip()).is_dir())

    def test_shell_fails_closed_on_bad_config(self):
        self.write_config("[dirs\n")
        r = self.run_sh()
        self.assertNotEqual(r.returncode, 0)
        self.assertEqual(r.stdout.strip(), "")


class Consumers(HermeticHome):
    def test_dump_manifest_reads_resolved_root(self):
        root = self.home / "m"
        root.mkdir()
        (root / "a.bin").write_bytes(b"x")
        (root / "MANIFEST.txt").write_text("a.bin | 9dd4e461268c8034f5c8564e155c67a6 | t | n\n")
        self.write_config(f'[dirs]\ndumps = "{root}"\n')
        r = subprocess.run(["bash", str(REPO / "tools" / "dump-manifest.sh"), "--check"],
                           capture_output=True, text=True, timeout=60, env=dict(os.environ))
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn(f"Dump manifest: {root}", r.stdout)
        self.assertIn("OK", r.stdout)

    def test_dump_manifest_default_missing_does_not_create(self):
        r = subprocess.run(["bash", str(REPO / "tools" / "dump-manifest.sh")],
                           capture_output=True, text=True, timeout=60, env=dict(os.environ))
        self.assertEqual(r.returncode, 1)
        self.assertIn(str(dumps.default_root()), r.stderr)
        self.assertFalse(dumps.default_root().exists())

    def test_dumps_trim_uses_resolved_root(self):
        spec = importlib.util.spec_from_file_location("dumps_trim", TOOLS / "dumps-trim.py")
        dt = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(dt)
        os.environ[dumps.ENV_VAR] = str(self.home / "absent")
        with mock.patch("sys.stdout"), mock.patch("sys.stderr") as err, \
                mock.patch.object(dt.subprocess, "run") as run:
            self.assertEqual(dt.main([]), 2)  # a missing root is not a clean, empty trim
        text = "".join(c.args[0] for c in err.write.call_args_list)
        self.assertIn(str(self.home / "absent"), text)
        self.assertIn("NS_DUMPS_DIR", text)
        run.assert_not_called()  # stopped before git/gh


class Doctor(HermeticHome):
    def test_default_not_created_is_ok_and_not_created(self):
        ch = dumps.doctor_check()
        self.assertEqual(ch.status, preflight.OK)
        self.assertIn("[default]", ch.detail)
        self.assertIn("not created yet", ch.detail)
        self.assertFalse(dumps.default_root().exists())

    def test_existing_writable_env_root(self):
        root = self.home / "w"
        root.mkdir()
        os.environ[dumps.ENV_VAR] = str(root)
        ch = dumps.doctor_check()
        self.assertEqual(ch.status, preflight.OK)
        self.assertIn(f"{root} [env: $NS_DUMPS_DIR]; exists, writable", ch.detail)

    def test_missing_explicit_root_warns(self):
        self.write_config(f'[dirs]\ndumps = "{self.home / "nope"}"\n')
        ch = dumps.doctor_check()
        self.assertEqual(ch.status, preflight.WARN)
        self.assertIn("[config:", ch.detail)
        self.assertIn("does not exist", ch.detail)

    @unittest.skipIf(os.geteuid() == 0, "root ignores directory permissions")
    def test_unwritable_root_warns(self):
        root = self.home / "ro"
        root.mkdir()
        root.chmod(stat.S_IRUSR | stat.S_IXUSR)
        os.environ[dumps.ENV_VAR] = str(root)
        try:
            ch = dumps.doctor_check()
        finally:
            root.chmod(stat.S_IRWXU)  # before tearDown removes the temp HOME
        self.assertEqual(ch.status, preflight.WARN)
        self.assertIn("not writable", ch.detail)

    def test_bad_config_warns_never_fails(self):
        self.write_config("[dirs\n")
        self.assertEqual(dumps.doctor_check().status, preflight.WARN)

    def test_sheep_doctor_reports_it_under_its_own_scope(self):
        loader = importlib.machinery.SourceFileLoader("sheep_cli_dumps", str(TOOLS / "sheep"))
        spec = importlib.util.spec_from_loader("sheep_cli_dumps", loader)
        sheep = importlib.util.module_from_spec(spec)
        loader.exec_module(sheep)
        self.assertIn(dumps.SCOPE_DEV, sheep.SCOPE_HELP)
        self.assertIn("dumps_mod.doctor_check()", inspect.getsource(sheep.cmd_doctor))
        for scopes in sheep.GATING_SCOPES.values():
            self.assertNotIn(dumps.SCOPE_DEV, scopes)


# ── Guard: no tracked code names the old maintainer dumps path ─────────────────────────────
#
# Scope: every tracked file except Markdown and the top-level docs/ tree (historical evidence
# docs keep the paths they cite). Each allowlist entry is a glob with a reason; entries with a
# count pin that file's number of occurrences, so an allowlisted file cannot quietly gain a new
# hardcoded default.
ALLOWLIST: dict[str, tuple[int | None, str]] = {
    ".github/workflows/golden-path.yml": (
        1, "sets NS_DUMPS_DIR explicitly for the maintainer's self-hosted Mac runner"),
    "SheepShaver/docs/*": (
        None, "diagnostic registry receipts: historical evidence citations, docs not code"),
    "*/fixtures/*": (
        None, "byte-pinned logs/manifests captured on the maintainer host; editing them changes "
              "the evidence the tests replay"),
    "SheepShaver/tools/test-data/*": (
        None, "recorded oracle provenance JSON; historical evidence, byte-pinned"),
    "SheepShaver/src/kpx_cpu/src/cpu/ppc/ns_m18_addresses.inc": (
        None, "generated from docs/newworld-boot/addresses.tsv; evidence citations in row text"),
    "SheepShaver/tools/experimental/wp4-dec-api-shape/admission_contract.py": (
        1, "sealed one-use research packet: runner.py hash-binds this source and copies it "
           "into an isolated `python -I -S` packet that cannot import sheeplib; its REGISTRY "
           "location is part of the reviewed contract. Change it only with that contract"),
    # Historical evidence citations in comments/docstrings: they name where a past run's
    # receipts live, not where a tool reads or writes.
    "SheepShaver/e2e/sse2e/install_stall.py": (1, "comment: #3245 evidence citation"),
    "SheepShaver/e2e/sse2e/shutdown_wait.py": (2, "docstring: #2502 census citation"),
    "SheepShaver/e2e/sse2e/uidump.py": (2, "comment: #2502/#2519 evidence citation"),
    "SheepShaver/e2e/tests/test_appleworks_smoke.py": (1, "comment: alpha smoke evidence"),
    "SheepShaver/e2e/tests/test_audio_922.py": (1, "docstring: audio evidence citation"),
    "SheepShaver/e2e/tests/test_fast_path.py": (1, "docstring: #3175 evidence citation"),
    "SheepShaver/e2e/tests/test_install_patch_receipt.py": (1, "docstring: source-run citation"),
    "SheepShaver/e2e/tests/test_install_stall.py": (1, "docstring: fixture provenance"),
    "SheepShaver/e2e/tests/test_net_fetch_922.py": (2, "comment: #3634/#3643 probe citation"),
    "SheepShaver/e2e/tests/test_shared_folder_convergence.py": (1, "docstring: #2559 receipt"),
    "SheepShaver/e2e/tests/test_system_alert.py": (3, "comments: system-alert/#3175 evidence"),
    "SheepShaver/src/Unix/main_unix.cpp": (1, "comment: #1981 calibration evidence"),
    "SheepShaver/src/include/ns_memretry_token.h": (1, "comment: #1621 leaf-PC evidence"),
    "SheepShaver/src/include/wp4_ext_trial.h": (1, "comment: #3117 QEMU score evidence"),
    "SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp": (1, "comment: 2026-09-17 run citation"),
    "SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp": (1, "comment: #1451 receipt citation"),
    "SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-execute.cpp": (1, "comment: #1653 RAM dump citation"),
    "SheepShaver/src/machine/dev_ata.cpp": (2, "comments: #2524 / ATA INTRQ evidence"),
    "SheepShaver/src/machine/test_nk_window_guard.cpp": (1, "comment: #1704 fixture source"),
    "SheepShaver/src/machine/test_ns_fault_handoff.cpp": (1, "comment: cleanup-record citation"),
    "SheepShaver/src/machine/test_vm_data_realm.cpp": (1, "comment: #1653 fixture source"),
    "SheepShaver/tools/boot-profiles/heavy-finder-v0227-vmon.profile": (
        1, "comment: #1370 evidence citation"),
    "SheepShaver/tools/sheeplib/media.py": (1, "comment: disk-size evidence citation"),
    "SheepShaver/tools/sheeplib/preformat.py": (1, "docstring: #2640 evidence citation"),
    "SheepStation/src-tauri/src/vm.rs": (1, "doc comment: disk-size evidence citation"),
}


def in_guard_scope(path: str) -> bool:
    return not (path.endswith(".md") or path.startswith("docs/"))


def allow_entry(path: str):
    for pattern, entry in ALLOWLIST.items():
        if fnmatch.fnmatch(path, pattern):
            return pattern, entry
    return None


class NoHardcodedDumpsPath(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        try:
            out = subprocess.run(["git", "-C", str(REPO), "ls-files", "-z"], capture_output=True,
                                 timeout=60, check=True).stdout
        except (OSError, subprocess.SubprocessError) as exc:
            raise unittest.SkipTest(f"git ls-files unavailable: {exc}")
        cls.files = [p for p in out.decode().split("\0") if p and in_guard_scope(p)]

    def hits(self):
        found: dict[str, int] = {}
        for rel in self.files:
            try:
                text = (REPO / rel).read_text(encoding="utf-8", errors="ignore")
            except (OSError, IsADirectoryError):
                continue
            n = text.count(OLD_ROOT) + len(SPLIT_FORM.findall(text))
            if n:
                found[rel] = n
        return found

    def test_no_unlisted_hardcoded_dumps_path(self):
        problems = []
        for rel, n in sorted(self.hits().items()):
            entry = allow_entry(rel)
            if entry is None:
                problems.append(f"{rel}: {n} occurrence(s); use sheeplib.dumps.dumps_root() "
                                "(or ns-dumps-root.sh), or allowlist it here with a reason")
            elif entry[1][0] is not None and n != entry[1][0]:
                problems.append(f"{rel}: {n} occurrence(s), allowlist pins {entry[1][0]} "
                                f"({entry[1][1]})")
        self.assertEqual(problems, [], "\n".join(problems))

    def test_every_allowlist_entry_has_a_reason_and_still_matches(self):
        hits = self.hits()
        for pattern, (_, reason) in ALLOWLIST.items():
            self.assertTrue(reason.strip(), pattern)
            self.assertTrue(any(fnmatch.fnmatch(p, pattern) for p in hits),
                            f"stale allowlist entry {pattern}: no occurrence left; remove it")

    def test_split_form_is_caught(self):
        self.assertTrue(SPLIT_FORM.search(f'Path("{_PARENT}") / "dumps"'))
        self.assertTrue(SPLIT_FORM.search(f"os.path.join('{_PARENT}', 'dumps')"))
        self.assertFalse(SPLIT_FORM.search(f'Path("{_PARENT}") / "bin-store"'))


if __name__ == "__main__":
    unittest.main()
