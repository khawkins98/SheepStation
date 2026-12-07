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
    build = tmp_path_factory.mktemp("inactive-prefs")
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
    exe = build / "inactive-prefs"
    subprocess.run(
        [compiler, "-std=c++17", "-I", str(build), "-I", str(src / "Unix"),
         "-I", str(src / "include"), str(tests / "fixtures/inactive_prefs.cpp"),
         str(src / "prefs.cpp"), str(src / "prefs_items.cpp"), "-o", str(exe)],
        check=True, timeout=60,
    )
    return exe


def probe(exe, tmp_path, config="", args=(), env=None):
    path = tmp_path / "test.prefs"
    path.write_text(config)
    return subprocess.run([exe, path, *args], env=env, text=True, capture_output=True,
                          check=True, timeout=10)


def test_defaults_and_profile(prefs_probe, tmp_path):
    result = probe(prefs_probe, tmp_path, "bootdriver -62\naltivec true\nkeyboardtype 7\n")
    assert result.stderr == ""
    assert "altivec=1 keyboardtype=7 bootdriver=-62" in result.stdout


@pytest.mark.parametrize("env", [{"OTHER_ROM": "1"}, {"OTHER_ARCH": "1"}, {"OTHER_HOST": "1"}])
def test_other_arms(prefs_probe, tmp_path, env):
    assert probe(prefs_probe, tmp_path, "altivec false\njit68k true\n", env=env).stderr == ""


def test_explicit_and_overridden_values(prefs_probe, tmp_path):
    config = "altivec false\nbootdriver -62\njit68k true\njit68k false\nkeyboardtype 7\n"
    args = ["--bootdriver", "-62", "--jit", "true", "--gfxaccel", "invalid"]
    result = probe(prefs_probe, tmp_path, config, args)
    names = [line.split()[1] for line in result.stderr.splitlines() if line.startswith("[PREFS]")]
    assert names == ["altivec", "jit", "bootdriver"]
    assert "altivec=0 keyboardtype=7 bootdriver=-62" in result.stdout


def test_remaining_native_controls(prefs_probe, tmp_path):
    keys = {"jit68k": "true", "ignoresegv": "false", "gfxaccel": "false", "bootdrive": "2",
            "seriala": "/dev/a", "serialb": "/dev/b", "noclipconversion": "true",
            "dsp": "/audio", "mixer": "/mixer"}
    result = probe(prefs_probe, tmp_path, "".join(f"{key} {value}\n" for key, value in keys.items()))
    assert {line.split()[1] for line in result.stderr.splitlines()} == keys.keys()


@pytest.mark.parametrize(("config", "args", "expected"), [
    ("altivec typo\n", [], "altivec=0"),
    ("altivec false\naltivec typo\n", [], "altivec=0"),
    ("", ["--bootdriver", "nonsense"], "bootdriver=0"),
    ("bootdriver 9\n", ["--bootdriver", "12oops"], "bootdriver=12"),
    ("bootdriver 9\nbootdriver 2Kjunk\n", [], "bootdriver=2048"),
])
def test_coerced_value_clears_provenance(prefs_probe, tmp_path, config, args, expected):
    result = probe(prefs_probe, tmp_path, config, args)
    assert expected in result.stdout
    assert "[PREFS]" not in result.stderr


def test_rejected_boolean_preserves_selection(prefs_probe, tmp_path):
    result = probe(prefs_probe, tmp_path, "altivec false\n", ["--altivec", "typo"])
    assert "altivec=0" in result.stdout
    assert "[PREFS] altivec is inactive" in result.stderr


def test_valid_assignment_after_coercion(prefs_probe, tmp_path):
    result = probe(prefs_probe, tmp_path, "bootdriver nonsense\n", ["--bootdriver", "+12"])
    assert "bootdriver=12" in result.stdout
    assert "[PREFS] bootdriver is inactive" in result.stderr
