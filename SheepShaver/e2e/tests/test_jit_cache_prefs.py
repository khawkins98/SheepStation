"""Exercise the production prefs parser and serializer without booting a guest."""
from pathlib import Path
import shutil
import subprocess

import pytest


@pytest.fixture(scope="module")
def prefs_probe(tmp_path_factory):
    compiler = shutil.which("c++")
    if compiler is None:
        pytest.skip("prefs regression needs a C++ compiler")
    build = tmp_path_factory.mktemp("jit-cache-prefs")
    tests = Path(__file__).resolve().parent
    src = tests.parents[1] / "src"
    # Use the real Unix sysdeps with just the configure definitions it needs
    # for prefs. The test can run on macOS and Linux without an emulator build.
    (build / "config.h").write_text(
        "#define EMULATED_PPC 1\n"
        "#define SIZEOF_SHORT __SIZEOF_SHORT__\n"
        "#define SIZEOF_INT __SIZEOF_INT__\n"
        "#define SIZEOF_LONG __SIZEOF_LONG__\n"
        "#define SIZEOF_LONG_LONG __SIZEOF_LONG_LONG__\n"
        "#define SIZEOF_VOID_P __SIZEOF_POINTER__\n",
        encoding="utf-8",
    )
    exe = build / "jit-cache-prefs"
    subprocess.run(
        [compiler, "-std=c++17", "-I", str(build), "-I", str(src / "Unix"),
         "-I", str(src / "include"), str(tests / "fixtures/jit_cache_prefs.cpp"),
         str(src / "prefs.cpp"), str(src / "prefs_items.cpp"), "-o", str(exe)],
        check=True, timeout=60,
    )
    return exe


def run_probe(exe, tmp_path, config, args, expected_bytes, expected_ram=16777216):
    prefs = tmp_path / "test.prefs"
    prefs.write_text(config, encoding="utf-8")
    result = subprocess.run([exe, prefs, *args], check=True, capture_output=True,
                            text=True, timeout=10)
    assert f"cache={expected_bytes} ram={expected_ram} argc=1\n" in result.stdout
    assert f"reloaded={expected_bytes}\n" in result.stdout
    return result


@pytest.mark.parametrize(("value", "expected"), [
    ("262144", 268435456), ("256M", 268435456), ("262144k", 268435456),
    ("1G", 1073741824), ("1K", 1024), ("0", 0), ("012", 12288),
    ("2097151", 2147482624),
])
def test_cli_normalizes_to_saved_bytes(prefs_probe, tmp_path, value, expected):
    result = run_probe(prefs_probe, tmp_path, "jitcachesize 64M\nramsize 16M\n",
                       ["--jitcachesize", value, "--ramsize", "33554432"],
                       expected, 33554432)
    assert result.stderr == ""
    help_line = result.stdout.split("--jitcachesize NUMBER\n", 1)[1].splitlines()[0]
    assert all(term in help_line for term in ("KiB", "K/M/G", "Prefs-file numbers are bytes"))
    assert "[default=" not in help_line


@pytest.mark.parametrize(("value", "expected"), [
    ("262144", 262144), ("268435456", 268435456), ("0x10000000", 268435456),
    ("256m", 268435456), ("1g", 1073741824), ("256M  # cache\r", 268435456),
    ("2147483647", 2147483647),
])
def test_prefs_file_retains_byte_units(prefs_probe, tmp_path, value, expected):
    result = run_probe(prefs_probe, tmp_path, f"jitcachesize {value}\n", [], expected)
    assert result.stderr == ""


@pytest.mark.parametrize(("value", "expected"), [
    ("128MB", 134217728), ("131072kb", 134217728), ("1gB", 1073741824),
    ("\t 128mB \t ; cache\r", 134217728), ("512M", 536870912),
])
def test_prefs_file_legacy_suffixes_and_warning_example(prefs_probe, tmp_path, value, expected):
    result = run_probe(prefs_probe, tmp_path, f"jitcachesize {value}\nramsize 48MB\n",
                       [], expected, 50331648)
    assert result.stderr == ""


@pytest.mark.parametrize("value", [
    "", "-1", "M", "256.5M", "256M!", "2G", "2097152K",
    "999999999999999999999",
])
def test_invalid_cli_and_prefs_preserve_prior_value(prefs_probe, tmp_path, value):
    result = run_probe(prefs_probe, tmp_path,
                       f"jitcachesize 64M\njitcachesize {value}\n",
                       ["--jitcachesize", value], 67108864)
    assert "Invalid jitcachesize preference" in result.stderr
    assert "Invalid value for '--jitcachesize'" in result.stderr


@pytest.mark.parametrize("value", ["128MBx", "128MiB", "128 MB", "128M B", "2GB", "2097152KB"])
def test_prefs_file_rejects_bad_suffixes_and_overflow(prefs_probe, tmp_path, value):
    result = run_probe(prefs_probe, tmp_path,
                       f"jitcachesize 64M\njitcachesize {value}\n", [], 67108864)
    assert "Invalid jitcachesize preference" in result.stderr


def test_complete_byte_suffix_remains_prefs_file_syntax(prefs_probe, tmp_path):
    result = run_probe(prefs_probe, tmp_path, "jitcachesize 128MB\n",
                       ["--jitcachesize", "256MB"], 134217728)
    assert "Invalid value for '--jitcachesize'" in result.stderr
    assert "Invalid jitcachesize preference" not in result.stderr


def test_missing_cli_cache_value_keeps_next_option(prefs_probe, tmp_path):
    result = run_probe(prefs_probe, tmp_path, "jitcachesize 64M\n",
                       ["--jitcachesize", "--ramsize", "33554432", "--jitcachesize"],
                       67108864, 33554432)
    assert result.stderr.count("Option '--jitcachesize' must be followed by a value") == 2


def test_prefs_byte_overflow_keeps_cli_default(prefs_probe, tmp_path):
    result = run_probe(prefs_probe, tmp_path, "jitcachesize 2147483648\n", [], 0)
    assert "Invalid jitcachesize preference" in result.stderr


@pytest.mark.parametrize(("config", "args", "expected"), [
    # ss-slot-boot --test-boot writes `noclipboard true`; the clipboard lane's argv opt-in wins.
    ("noclipboard true\n", [], "1"),
    ("noclipboard true\n", ["--noclipboard", "false"], "0"),
    # The emulator ignores an indented key, which is why ss-slot-boot only counts column 0.
    ("  noclipboard true\n", [], "0"),
    ("", [], "0"),
])
def test_noclipboard_prefs_and_argv_precedence(prefs_probe, tmp_path, config, args, expected):
    prefs = tmp_path / "clip.prefs"
    prefs.write_text(config, encoding="utf-8")
    result = subprocess.run([prefs_probe, prefs, *args], check=True, capture_output=True,
                            text=True, timeout=10)
    assert f"noclipboard={expected}\n" in result.stdout
