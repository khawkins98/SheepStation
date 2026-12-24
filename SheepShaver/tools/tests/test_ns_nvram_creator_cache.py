#!/usr/bin/env python3
"""Offline tests for ns_nvram_creator_cache.py (#3422 C): the content-keyed creator cache.

Every test builds a throwaway git repository with the creator's input layout and a FAKE builder
(a Python one-liner that writes target/release/silicon-sheep), with a stubbed toolchain runner,
so nothing here runs cargo, pnpm, node or needs proprietary assets or a real HOME.

The last class guards the key's COVERAGE on the real checkout: it walks build.rs's C++ include
closure and the Rust include_str!/include_bytes! targets and fails when one of those files is
outside KEY_PATHSPECS. Plain terms: if someone makes the creator read a new file, this test
says the cache key must learn about it, instead of the cache serving a binary built without it.
"""

from __future__ import annotations

import importlib.util
import os
import re
import subprocess
import sys
import tempfile
import time
import unittest
from unittest import mock
from pathlib import Path

HERE = Path(__file__).resolve().parents[1]
REPO = HERE.parents[1]
for _sub in (HERE, HERE / "core"):
    if str(_sub) not in sys.path:
        sys.path.insert(0, str(_sub))
import ns_nvram_creator_cache as cache  # noqa: E402


def load_native_nvram():
    """sse2e/native_nvram.py by path, without the sse2e package (its __init__ arms guards)."""
    spec = importlib.util.spec_from_file_location(
        "native_nvram_under_test", REPO / "SheepShaver/e2e/sse2e/native_nvram.py")
    module = importlib.util.module_from_spec(spec)
    # Register before exec: native_nvram.py defines a @dataclass under `from __future__ import
    # annotations` (#3426's CreatorState), and dataclasses on Python <= 3.13 resolves string
    # annotations through sys.modules[cls.__module__]. Unregistered, that lookup is None and the
    # import raises AttributeError (CI on 3.12); 3.14+ no longer needs it. Plain terms: load the
    # module the way a normal import would, so it works on every supported Python.
    sys.modules[spec.name] = module
    try:
        spec.loader.exec_module(module)
    except BaseException:
        sys.modules.pop(spec.name, None)
        raise
    return module


TOOLCHAIN = {"rustc": "rustc 1.94.0", "cargo": "cargo 1.94.0", "node": "v24", "pnpm": "10.12.1",
             "c++": "clang 21", "xcrun": "26.0"}


def fake_runner(versions=None):
    versions = dict(TOOLCHAIN, **(versions or {}))

    def run(argv, cwd=None, env=None):
        return versions.get(Path(argv[0]).name, "<unknown>")
    return run


FILES = {
    ".gitignore": "node_modules/\ndist/\ntarget/\n",
    "SheepStation/index.html": "<html></html>\n",
    "SheepStation/package.json": '{"name": "siliconsheep"}\n',
    "SheepStation/pnpm-lock.yaml": "lockfileVersion: '9.0'\n",
    "SheepStation/vite.config.ts": "export default {}\n",
    "SheepStation/src/main.ts": "console.log(1)\n",
    "SheepStation/src-tauri/Cargo.toml": "[package]\nname = \"silicon-sheep\"\n",
    "SheepStation/src-tauri/Cargo.lock": "version = 4\n",
    "SheepStation/src-tauri/tauri.conf.json": "{}\n",
    "SheepStation/core/build.rs": "fn main() {}\n",
    "SheepStation/src-tauri/build.rs": "fn main() {}\n",
    "SheepStation/src-tauri/src/main.rs": "fn main() {}\n",
    "SheepShaver/src/include/nvram_store.h": "// header\n",
    "SheepShaver/src/Unix/nvram_store_unix.cpp": "// owner\n",
    "SheepShaver/src/Unix/main_unix.cpp": "// not a creator input\n",
    "README.md": "not a creator input\n",
}


def git(repo, *args):
    subprocess.run(["git", "-C", str(repo), *args], check=True, capture_output=True, timeout=60)


class Fixture(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        base = Path(self.tmp.name)
        self.repo = (base / "repo").resolve()
        self.root = base / "cache"
        self.make_repo(self.repo)
        self.env = {"PATH": os.environ.get("PATH", ""), "HOME": "",
                    "NS_NVRAM_CREATOR_CACHE": str(self.root),
                    "GIT_CONFIG_NOSYSTEM": "1", "GIT_CONFIG_GLOBAL": os.devnull}
        self.target = self.repo / cache.TARGET_REL
        self.count = base / "builds"

    def tearDown(self):
        self.tmp.cleanup()

    def make_repo(self, repo, files=FILES):
        repo.mkdir(parents=True)
        for rel, text in files.items():
            path = repo / rel
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text)
        env = dict(os.environ, GIT_CONFIG_NOSYSTEM="1", GIT_CONFIG_GLOBAL=os.devnull)
        for args in (["init", "-q"], ["add", "-A"],
                     ["-c", "user.name=t", "-c", "user.email=t@t", "commit", "-qm", "base"]):
            subprocess.run(["git", "-C", str(repo), *args], check=True, capture_output=True, env=env, timeout=60)
        # A frozen install leaves pnpm's copy of the lockfile here (checked before storing).
        modules = repo / "SheepStation/node_modules/.pnpm"
        modules.mkdir(parents=True)
        (modules / "lock.yaml").write_bytes((repo / "SheepStation/pnpm-lock.yaml").read_bytes())

    def builder(self, repo=None, payload="binary-v1", status=0):
        """A fake creator build: counts itself and writes `payload` as the binary."""
        target = (repo or self.repo) / cache.TARGET_REL
        code = ("import pathlib,sys;"
                f"c=pathlib.Path({str(self.count)!r});c.write_text(str(int(c.read_text() or 0)+1) if c.exists() else '1');"
                f"t=pathlib.Path({str(target)!r});t.parent.mkdir(parents=True,exist_ok=True);"
                f"t.write_text({payload!r});t.chmod(0o755);sys.exit({status})")
        return ["--", sys.executable, "-c", code]

    def builds(self):
        return int(self.count.read_text()) if self.count.exists() else 0

    def run_cache(self, repo=None, runner=None, env=None, **kw):
        repo = repo or self.repo
        return cache.main(["--repo", str(repo), *self.builder(repo, **kw)],
                          env=env or self.env, runner=runner or fake_runner())

    def key(self, repo=None, runner=None, env=None):
        return cache.compute_key(repo or self.repo, env or self.env, runner or fake_runner())[0]


class KeyTests(Fixture):
    def test_same_inputs_same_key(self):
        self.assertEqual(self.key(), self.key())
        twin = Path(self.tmp.name) / "twin"
        self.make_repo(twin)
        self.assertEqual(self.key(), self.key(twin.resolve()), "key must not depend on the path")

    def edit_commit(self, rel, text):
        (self.repo / rel).write_text(text)
        git(self.repo, "-c", "user.name=t", "-c", "user.email=t@t", "commit", "-qam", "edit")

    def test_each_input_changes_key(self):
        for rel in ("SheepStation/src-tauri/src/main.rs", "SheepStation/src-tauri/Cargo.lock",
                    "SheepStation/src/main.ts", "SheepStation/pnpm-lock.yaml",
                    "SheepShaver/src/include/nvram_store.h"):
            with self.subTest(rel=rel):
                before = self.key()
                self.edit_commit(rel, (self.repo / rel).read_text() + "// changed\n")
                self.assertNotEqual(before, self.key())

    def test_unrelated_file_keeps_key(self):
        before = self.key()
        self.edit_commit("SheepShaver/src/Unix/main_unix.cpp", "// emulator edit\n")
        self.edit_commit("README.md", "docs edit\n")
        self.assertEqual(before, self.key())

    def test_toolchain_changes_key(self):
        before = self.key()
        for tool in ("rustc", "cargo", "node", "pnpm", "c++"):
            with self.subTest(tool=tool):
                self.assertNotEqual(before, self.key(runner=fake_runner({tool: "other 9.9"})))

    def test_build_env_changes_key(self):
        self.assertNotEqual(self.key(), self.key(env=dict(self.env, RUSTFLAGS="-Copt-level=1")))

    def test_dirty_untracked_and_staged_bypass(self):
        cases = {
            "modified": lambda: (self.repo / "SheepStation/src-tauri/src/main.rs").write_text("x"),
            "untracked": lambda: (self.repo / "SheepStation/src-tauri/src/new.rs").write_text("x"),
            "staged": lambda: ((self.repo / "SheepStation/src/main.ts").write_text("y"),
                               git(self.repo, "add", "SheepStation/src/main.ts")),
            "dotenv": lambda: (self.repo / "SheepStation/.env.local").write_text("VITE_X=1"),
        }
        for name, dirty in cases.items():
            with self.subTest(name=name):
                git(self.repo, "reset", "-q", "--hard")
                git(self.repo, "clean", "-qfd", "SheepStation/src-tauri/src")
                for env_file in (self.repo / "SheepStation").glob(".env*"):
                    env_file.unlink()
                self.key()  # clean again
                dirty()
                with self.assertRaises(cache.Bypass):
                    self.key()

    def test_ignored_build_outputs_do_not_bypass(self):
        (self.repo / "SheepStation/dist").mkdir()
        (self.repo / "SheepStation/dist/index.js").write_text("built")
        self.target.parent.mkdir(parents=True)
        self.target.write_text("old")
        self.key()

    def test_redirected_target_bypasses(self):
        with self.assertRaises(cache.Bypass):
            self.key(env=dict(self.env, CARGO_TARGET_DIR="/tmp/shared"))


class FlowTests(Fixture):
    def test_miss_then_hit(self):
        self.assertEqual(self.run_cache(), 0)
        self.assertEqual(self.builds(), 1)
        entry = self.root / self.key()
        self.assertEqual((entry / "silicon-sheep").read_text(), "binary-v1")
        self.target.unlink()
        self.assertEqual(self.run_cache(payload="must-not-run"), 0)
        self.assertEqual(self.builds(), 1, "a hit must not build")
        self.assertEqual(self.target.read_text(), "binary-v1")
        self.assertTrue(os.access(self.target, os.X_OK))

    def test_hit_in_second_checkout(self):
        self.run_cache()
        twin = (Path(self.tmp.name) / "twin").resolve()
        self.make_repo(twin)
        self.run_cache(repo=twin, payload="must-not-run")
        self.assertEqual(self.builds(), 1)
        self.assertEqual((twin / cache.TARGET_REL).read_text(), "binary-v1")

    def test_failed_build_status_propagates_and_stores_nothing(self):
        self.assertEqual(self.run_cache(status=3), 3)
        self.assertFalse((self.root / self.key()).exists())

    def test_dirty_tree_builds_and_does_not_store(self):
        (self.repo / "SheepStation/src-tauri/src/main.rs").write_text("fn main() { wip() }")
        self.assertEqual(self.run_cache(), 0)
        self.assertEqual(self.builds(), 1)
        self.assertFalse(self.root.exists() and any(self.root.iterdir()))

    def test_opt_out(self):
        for value in ("off", "OFF", "0"):
            with self.subTest(value=value):
                self.assertEqual(self.run_cache(env=dict(self.env, NS_NVRAM_CREATOR_CACHE=value)), 0)
                self.assertFalse(self.root.exists())
        no_home = {k: v for k, v in self.env.items() if k != "NS_NVRAM_CREATOR_CACHE"}
        self.assertIsNone(cache.cache_root(no_home), "empty HOME must not invent a cache dir")
        self.assertEqual(self.builds(), 3)

    def test_stale_node_modules_not_stored(self):
        (self.repo / "SheepStation/node_modules/.pnpm/lock.yaml").write_text("older lock")
        self.run_cache()
        self.assertFalse((self.root / self.key()).exists())

    def test_damaged_entry_is_a_miss(self):
        self.run_cache()
        entry = self.root / self.key()
        (entry / "silicon-sheep").write_text("truncated")
        self.run_cache(payload="binary-v2")
        self.assertEqual(self.builds(), 2)
        self.assertEqual((entry / "silicon-sheep").read_text(), "binary-v2")

    def test_build_after_hit_removes_placed_copy_first(self):
        """cargo must emit its own output, not leave a copy it did not build in place."""
        self.run_cache()
        self.run_cache()  # hit: placed copy + marker
        (self.repo / "SheepStation/src-tauri/src/main.rs").write_text("fn main() { wip() }")
        seen = Path(self.tmp.name) / "seen"
        code = (f"import pathlib;t=pathlib.Path({str(self.target)!r});"
                f"pathlib.Path({str(seen)!r}).write_text(str(t.exists()))")
        cache.main(["--repo", str(self.repo), "--", sys.executable, "-c", code],
                   env=self.env, runner=fake_runner())
        self.assertEqual(seen.read_text(), "False")

    def test_build_keeps_cargo_output(self):
        self.target.parent.mkdir(parents=True)
        self.target.write_text("cargo wrote this")
        (self.repo / "SheepStation/src-tauri/src/main.rs").write_text("dirty")
        seen = Path(self.tmp.name) / "seen"
        code = (f"import pathlib;t=pathlib.Path({str(self.target)!r});"
                f"pathlib.Path({str(seen)!r}).write_text(str(t.exists()))")
        cache.main(["--repo", str(self.repo), "--", sys.executable, "-c", code],
                   env=self.env, runner=fake_runner())
        self.assertEqual(seen.read_text(), "True")


class StoreTests(Fixture):
    def test_store_is_atomic_and_first_writer_wins(self):
        built = Path(self.tmp.name) / "built"
        built.write_text("first")
        self.assertTrue(cache.store(self.root, "k" * 32, {"schema": "t"}, built))
        built.write_text("second")
        self.assertFalse(cache.store(self.root, "k" * 32, {"schema": "t"}, built))
        self.assertEqual((self.root / ("k" * 32) / "silicon-sheep").read_text(), "first")
        self.assertEqual([p.name for p in self.root.iterdir()], ["k" * 32], "temp dirs left behind")
        self.assertIsNotNone(cache.lookup(self.root / ("k" * 32)))

    def test_partial_entry_is_never_a_hit(self):
        entry = self.root / ("p" * 32)
        entry.mkdir(parents=True)
        (entry / "silicon-sheep").write_text("no manifest")
        self.assertIsNone(cache.lookup(entry))

    def test_prune_keeps_most_recent(self):
        built = Path(self.tmp.name) / "built"
        built.write_text("x")
        for index in range(5):
            name = f"{index:032d}"
            cache.store(self.root, name, {}, built)
            os.utime(self.root / name, (1000 + index, 1000 + index))
        cache.prune(self.root, 2)
        self.assertEqual(sorted(p.name for p in self.root.iterdir()), [f"{3:032d}", f"{4:032d}"])


class FreshnessTests(Fixture):
    """The lane's own refusal (native_nvram.creator_path) against the cache's placement."""

    def creator_path(self, module=None):
        module = module or load_native_nvram()
        module.DEFAULT_CREATOR = self.target
        module.CREATOR_SOURCES = self.repo / "SheepStation/src-tauri"
        with mock.patch.dict(os.environ):
            os.environ.pop(module.CREATOR_ENV, None)
            return module, module.creator_path()

    def test_hit_is_accepted_even_when_entry_predates_sources(self):
        self.run_cache()
        entry_binary = self.root / self.key() / "silicon-sheep"
        os.utime(entry_binary, (1, 1))  # cached long ago
        future = time.time() - 5
        for source in (self.repo / "SheepStation/src-tauri").rglob("*"):
            if source.is_file():
                os.utime(source, (future, future))  # sources checked out after the entry
        self.target.unlink()
        self.run_cache(payload="must-not-run")
        self.assertEqual(self.builds(), 1)
        self.assertEqual(self.creator_path()[1], self.target)

    def test_stale_binary_still_refused(self):
        self.run_cache()
        self.run_cache()  # hit
        later = time.time() + 60
        source = self.repo / "SheepStation/src-tauri/src/main.rs"
        source.write_text("fn main() { edited() }")
        os.utime(source, (later, later))
        module = load_native_nvram()
        with self.assertRaisesRegex(module.Unavailable, "older than main.rs"):
            self.creator_path(module)

    def test_stale_binary_refused_for_build_rs_and_shared_cpp_sources(self):
        build_rs = self.repo / "SheepStation/core/build.rs"
        cpp = self.repo / "SheepShaver/src/Unix/nvram_store_unix.cpp"
        header = self.repo / "SheepShaver/src/include/nvram_store.h"
        build_rs.write_text(
            'fn main() {\n'
            '    let root = std::path::Path::new("../../SheepShaver/src");\n'
            '    let sources = ["Unix/nvram_store_unix.cpp"];\n'
            '    let _ = (root, sources);\n'
            '}\n'
        )
        cpp.write_text('#include "nvram_store.h"\n')
        git(self.repo, "-c", "user.name=t", "-c", "user.email=t@t", "commit", "-qam", "cpp")

        self.run_cache()
        built = self.target.stat().st_mtime
        module = load_native_nvram()
        module.DEFAULT_CREATOR = self.target
        module.CREATOR_SOURCES = self.repo / "SheepStation/src-tauri"
        later = built + 60

        for edited in (build_rs, cpp, header):
            with self.subTest(edited=edited.name):
                os.utime(edited, (later, later))
                with mock.patch.dict(os.environ):
                    os.environ.pop(module.CREATOR_ENV, None)
                    state = module.creator_state()
                    self.assertEqual(state.problem, "stale")
                    self.assertEqual(state.newer.name, edited.name)
                    with self.assertRaisesRegex(module.Unavailable, f"older than {re.escape(edited.name)}"):
                        module.creator_path()
                os.utime(edited, (built - 60, built - 60))


class KeyCoverageTests(unittest.TestCase):
    """Every file the real creator build reads must be inside KEY_PATHSPECS."""

    def tracked_inputs(self):
        out = subprocess.run(["git", "-C", str(REPO), "ls-files", "-z", "--", *cache.KEY_PATHSPECS],
                             capture_output=True, check=True, timeout=60).stdout
        return {REPO / p.decode() for p in out.split(b"\0") if p}

    def build_rs_closure(self):
        app = REPO / "SheepStation/core"
        text = (app / "build.rs").read_text()
        src = REPO / "SheepShaver/src"
        include = src / "include"
        start = [src / s for s in re.findall(r'"((?:Unix|machine)/[\w./]+\.(?:cpp|hpp|h))"', text)]
        start += [src / "Unix" / h for h in re.findall(r'"(nvram_[\w]+\.hpp)"', text)]
        self.assertGreater(len(start), 5, "build.rs source list not recognised; update this test")
        start += [app / name for name in re.findall(r'\.file\("(src/[\w./]+\.(?:c|mm))"\)', text)]
        seen, queue = set(), list(start)
        while queue:
            path = queue.pop()
            if path in seen:
                continue
            seen.add(path)
            for name in re.findall(r'^\s*#\s*include\s+"([^"]+)"', path.read_text(errors="replace"), re.M):
                for candidate in (path.parent / name, include / name):
                    if candidate.is_file():
                        queue.append(candidate.resolve())
                        break
        return seen

    def rust_includes(self):
        found = set()
        roots = [REPO / "SheepStation" / crate / "src" for crate in ("src-tauri", "core")]
        for rs in (path for root in roots for path in root.rglob("*.rs")):
            for rel in re.findall(r'include_(?:str|bytes)!\(\s*"([^"]+)"', rs.read_text()):
                found.add((rs.parent / rel).resolve())
        return found

    def test_build_inputs_are_keyed(self):
        if not (REPO / ".git").exists():
            self.skipTest("not a git checkout")
        keyed = self.tracked_inputs()
        missing = sorted(str(p.relative_to(REPO)) for p in self.build_rs_closure() | self.rust_includes()
                         if p.resolve() not in keyed)
        self.assertEqual(missing, [], "creator inputs outside KEY_PATHSPECS in ns_nvram_creator_cache.py")

    def test_creator_staleness_covers_build_rs_and_cpp_closure(self):
        module = load_native_nvram()
        app = REPO / "SheepStation/src-tauri"
        tracked = {p.resolve() for p in module.creator_source_files(app)}
        expected = self.build_rs_closure() | {app / "build.rs", app.parent / "core/build.rs"}
        missing = sorted(str(p.relative_to(REPO)) for p in expected if p.resolve() not in tracked)
        self.assertEqual(missing, [], "creator inputs missing from native_nvram.creator_source_files")


class GitTimeoutTests(unittest.TestCase):
    def test_git_timeout_raises_bypass(self):
        import subprocess
        from unittest.mock import patch
        with patch.object(
            cache.subprocess,
            "run",
            side_effect=subprocess.TimeoutExpired(["git", "status"], 60),
        ) as run_mock:
            with self.assertRaisesRegex(cache.Bypass, "timed out"):
                cache.git(REPO, "status")
        self.assertEqual(run_mock.call_args.kwargs.get("timeout"), 60)


if __name__ == "__main__":
    unittest.main()
