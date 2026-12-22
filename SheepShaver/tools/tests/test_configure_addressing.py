#!/usr/bin/env python3
"""Host-only contract tests for generated direct-addressing option parsing."""

from concurrent.futures import ThreadPoolExecutor
import hashlib
import os
from pathlib import Path
import platform
import shutil
import stat
import subprocess
import sys
import tempfile
import textwrap
import unittest


UNIX_SOURCE = Path(__file__).resolve().parents[2] / "src/Unix"
M4_SOURCE = UNIX_SOURCE / "m4"
SHARED_UNIX_SOURCE = UNIX_SOURCE
# The wrapper's stable parser-only result. It is deliberately a complete
# literal, so config.h checks cannot pass on a shared prefix.
CANONICAL_OFFSET = "0x400000000000"

# Lower- and uppercase-prefix controls, bare and with the one suffix the
# build's own configure invocation uses.
PREFIX_CASE_OFFSETS = tuple(
    prefix + "400000000000" + suffix
    for prefix in ("0x", "0X") for suffix in ("", "ULL"))

# Every suffix spelling the parser's awk pattern admits, plus one mixed-case
# hex digit body. The uppercase-prefix arms are covered by PREFIX_CASE_OFFSETS;
# keep this matrix on `0x` so each suffix spelling has one focused
# direct-probe witness rather than duplicating the matrix.
SUFFIX_ORDER_LITERALS = (
    "0x4000U", "0x4000u", "0x4000L", "0x4000l", "0x4000LL",
    "0x4000ll", "0x4000UL", "0x4000Ul", "0x4000uL", "0x4000ul",
    "0x4000ULL", "0x4000Ull", "0x4000uLL", "0x4000ull", "0x4000LU",
    "0x4000Lu", "0x4000lU", "0x4000lu", "0x4000LLU", "0x4000LLu",
    "0x4000llU", "0x4000llu", "0xAbCdULL")

# Serial per-configure budget. Each run is a complete generated configure
# (hundreds of compiler probes), ~20 s on a 10-core arm64 host. The budget is
# multiplied by the number of concurrent runs below, so the bound per run stays
# the same share of the machine it had serially; a tighter wall clock would
# fail a healthy run under self-inflicted CPU contention (the #1595 hazard),
# which is a different, and worse, defect than being slow to notice a hang.
# This is a HANG BOUND, not an assertion: no test claims a configure is fast. It was 90 s;
# at load 150+ autogen.sh and the configure runs outran that with nothing wrong, so it is
# also the bound for setUpClass's autogen.sh and the 30 s allocator-wrapper case.
CONFIGURE_TIMEOUT_S = 300


def configure_jobs():
    """Concurrent full-configure runs. NS_CONFIGURE_ADDRESSING_JOBS=1 is serial."""
    override = os.environ.get("NS_CONFIGURE_ADDRESSING_JOBS")
    if override:
        return max(1, int(override))
    return max(1, os.cpu_count() or 1)


class ConfigureAddressingContract(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        cls.root = Path(cls.temp.name)
        cls.source = cls.root / "Unix"
        cls.source.mkdir()
        # Regeneration needs only the checked-in autotools inputs named here.
        # Deliberately copying these one by one prevents a previously configured
        # checkout from supplying generated scripts, logs, binaries, or objects.
        for name in ("autogen.sh", "configure.ac", "Makefile.in", "install-sh",
                     "main_unix.cpp", "mkinstalldirs"):
            shutil.copy2(UNIX_SOURCE / name, cls.source / name)
        for name in ("config.guess", "config.sub"):
            shutil.copy2(SHARED_UNIX_SOURCE / name, cls.source / name)
        # autogen.sh always passes -I m4 to aclocal. Copy its five tracked
        # project macros explicitly; do not follow the source-tree symlink or
        # admit untracked generated files from a configured checkout.
        (cls.source / "m4").mkdir()
        for name in ("egrep.m4", "esd.m4", "gettext.m4", "gtk-2.0.m4", "gtk.m4"):
            shutil.copy2(M4_SOURCE / name, cls.source / "m4" / name)
        # configure.ac emits the macOS bundle metadata next to Unix/. The parser
        # test needs that declared output input, but does not copy or build the
        # rest of the source tree.
        (cls.root / "MacOSX").mkdir()
        shutil.copy2(UNIX_SOURCE.parent / "MacOSX/Info.plist.in",
                     cls.root / "MacOSX/Info.plist.in")
        # Copy the SheepSSL stamp script and patch so out-of-tree --with-sheepssl
        # configure contract tests resolve $srcdir/../sheepssl/build-gnutls.sh.
        (cls.root / "sheepssl").mkdir()
        for name in ("build-gnutls.sh", "gnutls-sslv2-hello-resume.patch"):
            shutil.copy2(UNIX_SOURCE.parent / "sheepssl" / name,
                         cls.root / "sheepssl" / name)
        for tool in ("aclocal", "autoheader", "autoconf", "awk", "cc", "c++"):
            if shutil.which(tool) is None:
                raise AssertionError(f"configure-addressing test requires host tool: {tool}")
        generated = subprocess.run(
            ["./autogen.sh"], cwd=cls.source,
            env={**os.environ, "NO_CONFIGURE": "1"}, text=True,
            capture_output=True, timeout=CONFIGURE_TIMEOUT_S)
        if generated.returncode != 0:
            raise AssertionError(generated.stdout + generated.stderr)
        cls.configure = cls.source / "configure"
        cls.source_sha = hashlib.sha256((cls.source / "configure.ac").read_bytes()).hexdigest()
        cls.generated_sha = hashlib.sha256(cls.configure.read_bytes()).hexdigest()
        # The 27 direct-probe configure runs are independent autotools
        # invocations, each in its own build directory with its own compiler
        # wrapper and log. They were ~540 s serial (#1594, half of
        # test-tools-ci), so they run concurrently: every run is still a
        # complete, unmodified generated configure, nothing is cached or
        # shared between runs, and each per-literal test method below asserts
        # on exactly the run for its literal. The pool starts on first demand
        # (not here) so a failed autogen reports itself without spawning work.
        cls.jobs = configure_jobs()
        cls.pool = None
        cls.direct_probe_runs = {}
        print("CONFIGURE-ADDRESSING source_sha256=" + cls.source_sha,
              "generated_sha256=" + cls.generated_sha,
              "platform=" + platform.platform(),
              "configure_jobs=" + str(cls.jobs))

    @classmethod
    def tearDownClass(cls):
        if cls.pool is not None:
            cls.pool.shutdown(wait=True, cancel_futures=True)
        cls.temp.cleanup()

    @classmethod
    def allocator_wrapper(cls, directory, offset):
        """Write a CXX wrapper for only configure's direct-address probe.

        The generated probe links `vm_alloc.cpp` and asks the host allocator to
        reserve its candidate address.  That reservation is an allocator test,
        not parser evidence, and the requested Apple Silicon offset is
        unavailable on some otherwise valid CI hosts.  Delegate every ordinary
        compiler invocation; replace only the probe that carries the exact
        `-DNATMEM_OFFSET=` argv with a successful executable that prints the
        canonical offset.  The wrapper log proves the generated configure did
        pass that literal through its real compiler command.

        The wrapper and its log live in `directory`, one per configure run:
        concurrent runs must not rewrite a script another configure is
        mid-exec on, nor share a log that could carry a neighbour's argv.
        """
        wrapper = directory / "cxx-wrapper.py"
        log = directory / ("wrapper-" + offset.replace("x", "") + ".log")
        wrapper.write_text(textwrap.dedent("""\
            #!/usr/bin/env python3
            import os
            from pathlib import Path
            import stat
            import sys

            args = sys.argv[1:]
            source = next((Path(arg) for arg in args if arg.endswith("conftest.cpp")), None)
            expected = os.environ["CONFIGURE_ADDRESSING_EXPECTED_OFFSET"]
            marker = "-DNATMEM_OFFSET=" + expected
            if source and source.exists() and marker in args:
                body = source.read_text(encoding="utf-8")
                if "../CrossPlatform/vm_alloc.cpp" not in body or "static const struct" not in body:
                    raise SystemExit("unexpected NATMEM allocator probe shape")
                output = Path(args[args.index("-o") + 1])
                output.write_text("#!/bin/sh\\nprintf '%s\\\\n' \\\"" + os.environ["CONFIGURE_ADDRESSING_CANONICAL_OFFSET"] + "\\\"\\n", encoding="utf-8")
                output.chmod(output.stat().st_mode | stat.S_IXUSR)
                Path(os.environ["CONFIGURE_ADDRESSING_WRAPPER_LOG"]).write_text(
                    " ".join(args) + "\\n", encoding="utf-8")
                raise SystemExit(0)
            os.execv(os.environ["CONFIGURE_ADDRESSING_REAL_CXX"],
                     [os.environ["CONFIGURE_ADDRESSING_REAL_CXX"], *args])
            """), encoding="utf-8")
        wrapper.chmod(wrapper.stat().st_mode | stat.S_IXUSR)
        return wrapper, log

    @classmethod
    def run_configure(cls, value, *, real_compiler, allocator_offset=None,
                      timeout=CONFIGURE_TIMEOUT_S, extra_args=(), extra_env=None):
        build = Path(tempfile.mkdtemp(dir=cls.root, prefix="build-"))
        env = dict(os.environ)
        if extra_env:
            env.update(extra_env)
        log = None
        if not real_compiler:
            env.update({"CC": "/usr/bin/false", "CXX": "/usr/bin/false"})
        else:
            env.setdefault("sdl3_CFLAGS", "-I.")
            env.setdefault("sdl3_LIBS", " ")
            if allocator_offset is not None:
                wrapper, log = cls.allocator_wrapper(build, allocator_offset)
                env.update({
                    "CXX": str(wrapper),
                    "CONFIGURE_ADDRESSING_REAL_CXX": shutil.which("c++"),
                    "CONFIGURE_ADDRESSING_EXPECTED_OFFSET": allocator_offset,
                    "CONFIGURE_ADDRESSING_CANONICAL_OFFSET": CANONICAL_OFFSET,
                    "CONFIGURE_ADDRESSING_WRAPPER_LOG": str(log),
                })
        has_sheepssl_opt = any(
            arg == "--with-sheepssl"
            or arg.startswith("--with-sheepssl=")
            or arg == "--without-sheepssl"
            for arg in extra_args
        )
        sheepssl_args = () if has_sheepssl_opt else ("--without-sheepssl",)
        args = [
            str(cls.configure), "--enable-addressing=" + value,
            "--without-gtk", "--without-esd", "--without-vdeplug",
            "--disable-sdl-audio", "--disable-jit", *sheepssl_args, *extra_args,
        ]
        got = subprocess.run(
            args, cwd=build, env=env, text=True, capture_output=True, timeout=timeout)
        return build, log, got

    @classmethod
    def direct_probe_run(cls, literal):
        """Return (build, wrapper_log, CompletedProcess) for one literal.

        First demand submits every direct-probe literal to the pool, so the
        whole matrix is in flight while the first method waits on its own run.
        A -k selection of one method therefore still configures all 27; that
        is the price of keeping the matrix concurrent inside plain unittest.
        """
        if cls.pool is None:
            cls.pool = ThreadPoolExecutor(max_workers=cls.jobs)
            timeout = CONFIGURE_TIMEOUT_S * cls.jobs
            for pending in PREFIX_CASE_OFFSETS + SUFFIX_ORDER_LITERALS:
                cls.direct_probe_runs[pending] = cls.pool.submit(
                    cls.run_configure, "direct," + pending, real_compiler=True,
                    allocator_offset=pending, timeout=timeout)
        return cls.direct_probe_runs[literal].result()

    def assert_literal_reaches_the_generated_direct_probe(self, literal):
        # Each form must reach the generated direct-addressing compiler argv.
        # A later generic compiler failure alone would not prove configure
        # selected the direct,0x* branch and consumed the literal.
        build, wrapper_log, got = self.direct_probe_run(literal)
        self.assertEqual(got.returncode, 0, got.stdout + got.stderr)
        self.assertIn("-DNATMEM_OFFSET=" + literal,
                      wrapper_log.read_text(encoding="utf-8"))
        self.assertIn("#define NATMEM_OFFSET " + CANONICAL_OFFSET,
                      (build / "config.h").read_text(encoding="utf-8").splitlines())

    def test_generated_configure_contains_the_tracked_parser(self):
        text = self.configure.read_text(encoding="utf-8")
        self.assertIn("direct,0[xX]*)", text)
        self.assertIn("printf '%sX\\n' \"$NATMEM_OFFSET\"", text)
        self.assertIn("invalid direct addressing offset", text)
        self.assertNotIn("NATMEM_OFFSET=`echo \"$enableval\"", text)

    def test_allocator_wrapper_refuses_a_non_allocator_conftest(self):
        offset = "0x400000000000"
        bad_probe = self.root / "unrelated-probe"
        bad_probe.mkdir()
        wrapper, log = self.allocator_wrapper(bad_probe, offset)
        source = bad_probe / "conftest.cpp"
        output = self.root / "must-not-be-created"
        source.write_text("int main() { return 0; }\n", encoding="utf-8")
        got = subprocess.run(
            [str(wrapper), str(source), "-o", str(output), "-DNATMEM_OFFSET=" + offset],
            env={**os.environ,
                 "CONFIGURE_ADDRESSING_REAL_CXX": shutil.which("c++"),
                 "CONFIGURE_ADDRESSING_EXPECTED_OFFSET": offset,
                 "CONFIGURE_ADDRESSING_CANONICAL_OFFSET": CANONICAL_OFFSET,
                 "CONFIGURE_ADDRESSING_WRAPPER_LOG": str(log)},
            text=True, capture_output=True, timeout=CONFIGURE_TIMEOUT_S)
        self.assertNotEqual(got.returncode, 0)
        self.assertFalse(output.exists())
        self.assertFalse(log.exists())

    def test_malformed_values_fail_before_the_compiler_probe(self):
        marker = self.root / "must-not-exist"
        malformed = {
            "attached garbage": "direct,0x4000BOGUS",
            "extra compiler token": "direct,0x4000 -DFOO=1",
            "invalid UU suffix": "direct,0x4000UU",
            "invalid uppercase-prefix UU suffix": "direct,0X4000UU",
            "invalid LLL suffix": "direct,0x4000LLL",
            "invalid ULU suffix": "direct,0x4000ULU",
            "newline garbage": "direct,0x4000\nGARBAGE",
            "empty record": "direct,0x4000\n\n0x5",
            "metacharacters": f"direct,0x$(touch {marker})",
        }
        for name, value in malformed.items():
            with self.subTest(name=name):
                _, _, got = self.run_configure(value, real_compiler=False)
                self.assertNotEqual(got.returncode, 0)
                self.assertIn("invalid direct addressing offset", got.stderr)
                self.assertNotIn("C compiler cannot create executables", got.stderr)
        self.assertFalse(marker.exists(), "configure executed metacharacters from the option")

    def test_without_vnc_excludes_vnc_server_and_lib(self):
        build, _, got = self.run_configure(
            "direct," + CANONICAL_OFFSET, real_compiler=True,
            allocator_offset=CANONICAL_OFFSET, extra_args=("--without-vnc",))
        self.assertEqual(got.returncode, 0, got.stdout + got.stderr)
        self.assertIn("VNC server support ............... : no", got.stdout)
        makefile = (build / "Makefile").read_text(encoding="utf-8")
        self.assertNotIn("../SDL/vnc_server.cpp", makefile)
        self.assertNotIn("-lvncserver", makefile)
        config_h = (build / "config.h").read_text(encoding="utf-8")
        self.assertNotIn("#define HAVE_LIBVNCSERVER", config_h)

    @unittest.skipUnless(sys.platform == "darwin", "SheepSSL configure path requires macOS")
    def test_sheepssl_out_of_tree_configure_finds_build_script_without_bracket_error(self):
        expected_stamp = subprocess.check_output(
            ["sh", str(self.root / "sheepssl/build-gnutls.sh"), "--expected-stamp"],
            text=True, timeout=30,
        ).strip()
        self.assertTrue(expected_stamp.startswith("sheepssl-deps "))

        # 1. Valid synthetic prefix under SHEEPSSL_DEPS_ROOT via default --with-sheepssl
        # exercises the `WANT_SHEEPSSL=yes` branch and verifies out-of-tree `$srcdir`
        # lookup plus portable POSIX `test` checks without `[: missing ']'`.
        deps_root = self.root / "fake-sheepssl-deps"
        prefix = deps_root / "gnutls-3.8.14-p1"
        (prefix / "share").mkdir(parents=True)
        (prefix / "lib").mkdir(parents=True)
        (prefix / "share/sheepssl-deps.stamp").write_text(expected_stamp + "\n", encoding="utf-8")
        for lib in ("libgnutls.a", "libhogweed.a", "libnettle.a", "libtasn1.a", "libgmp.a"):
            (prefix / "lib" / lib).write_bytes(b"")

        build, _, got = self.run_configure(
            "direct," + CANONICAL_OFFSET, real_compiler=True,
            allocator_offset=CANONICAL_OFFSET,
            extra_args=("--with-sheepssl",),
            extra_env={"SHEEPSSL_DEPS_ROOT": str(deps_root)},
        )
        self.assertEqual(got.returncode, 0, got.stdout + got.stderr)
        self.assertNotIn("missing ']'", got.stderr)
        self.assertNotIn("No such file or directory", got.stderr)
        self.assertIn("#define ENABLE_SHEEPSSL 1",
                      (build / "config.h").read_text(encoding="utf-8").splitlines())

        # 2. Missing stamp at an explicit --with-sheepssl=PREFIX fails cleanly with the
        # expected stamp computed from `$srcdir/../sheepssl/build-gnutls.sh` and no shell
        # syntax errors or stray `cat` errors.
        missing_prefix = self.root / "missing-sheepssl-prefix"
        _, _, missing_got = self.run_configure(
            "direct," + CANONICAL_OFFSET, real_compiler=True,
            allocator_offset=CANONICAL_OFFSET,
            extra_args=(f"--with-sheepssl={missing_prefix}",),
        )
        self.assertNotEqual(missing_got.returncode, 0)
        self.assertNotIn("missing ']'", missing_got.stderr)
        self.assertNotIn("No such file or directory", missing_got.stderr)
        self.assertIn(expected_stamp, missing_got.stderr)


def _direct_probe_test(literal):
    def test(self):
        self.assert_literal_reaches_the_generated_direct_probe(literal)
    # Python identifiers are case-sensitive, so 0x4000U and 0x4000u name
    # distinct methods; the literal is kept verbatim so a failure names the
    # exact spelling that broke without reading a subTest banner.
    test.__name__ = f"test_{literal}_reaches_the_generated_direct_probe"
    test.__doc__ = f"--enable-addressing=direct,{literal} reaches the direct probe argv."
    return test


# One test method per literal instead of one method holding 27 subTests
# (#1594): a failure names its literal, a runner can distribute or select
# them, and the count is visible in `-v` output.
for _literal in PREFIX_CASE_OFFSETS + SUFFIX_ORDER_LITERALS:
    _test = _direct_probe_test(_literal)
    setattr(ConfigureAddressingContract, _test.__name__, _test)
del _literal, _test


if __name__ == "__main__":
    unittest.main()
