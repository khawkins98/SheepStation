"""Contract tests for the `e2e-offline` tier in tools/gates.sh."""
import os
import shutil
import subprocess
from pathlib import Path

import pytest

REPO_ROOT = Path(__file__).resolve().parents[3]
GATES = REPO_ROOT / "tools" / "gates.sh"
RECEIPT = REPO_ROOT / "tools" / "gate_receipt.py"
SURFACES = REPO_ROOT / "tools" / "observer-tier-surfaces.txt"


def _init_fixture_repo(tmp_path: Path, *, with_venv: bool = True) -> tuple[Path, Path, Path]:
    root = tmp_path / "repo"
    (root / "tools").mkdir(parents=True)
    shutil.copy2(GATES, root / "tools" / "gates.sh")
    shutil.copy2(RECEIPT, root / "tools" / "gate_receipt.py")
    shutil.copy2(SURFACES, root / "tools" / "observer-tier-surfaces.txt")

    for line in SURFACES.read_text().splitlines():
        entry = line.strip()
        if not entry or entry.startswith("#"):
            continue
        target = root / entry
        target.parent.mkdir(parents=True, exist_ok=True)
        target.touch(exist_ok=True)

    for rel in (
        "SheepShaver/src/cpu.cpp",
        "SheepShaver/e2e/sse2e/sample.py",
        "SheepShaver/e2e/tests/test_sample.py",
        "docs/guide.md",
        "docs/newworld-boot/addresses.tsv",
        "README.md",
    ):
        path = root / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text("baseline\n")

    for doc_check in (
        "check_doc_links.py",
        "check_no_conflict_markers.py",
        "check_claim_references.py",
        "check_handoff_freshness.py",
        "check_recipes.py",
    ):
        (root / "tools" / doc_check).write_text("pass\n")
    (root / "SheepShaver" / "tools" / "core").mkdir(parents=True, exist_ok=True)
    shutil.copy2(REPO_ROOT / "SheepShaver" / "tools" / "core" / "ns_flock.py",
                 root / "SheepShaver" / "tools" / "core" / "ns_flock.py")
    shutil.copy2(REPO_ROOT / "SheepShaver" / "tools" / "core" / "ns_flock.py",
                 root / "SheepShaver" / "tools" / "ns_flock.py")

    if with_venv:
        venv_bin = root / "SheepShaver" / "e2e" / ".venv" / "bin"
        venv_bin.mkdir(parents=True)
        py = venv_bin / "python"
        py.write_text("#!/bin/sh\nexit 0\n")
        py.chmod(0o755)
        (root / "SheepShaver" / "e2e" / ".venv" / ".installed").write_text("installed\n")

    bindir = tmp_path / "bin"
    bindir.mkdir()
    calls = tmp_path / "make-calls.log"
    make_shim = bindir / "make"
    make_shim.write_text(
        "#!/bin/bash\n"
        'printf "%s\\n" "$*" >> "$MAKE_CALLS"\n'
        'case " $* " in\n'
        '  *" e2e-test "*) printf "5 passed in 0.05s\\n"; exit 0 ;;\n'
        '  *" e2e-test-host-integration "*)\n'
        '    echo "3 passed in 0.03s"; exit 0 ;;\n'
        '  *) echo "unexpected make target: $*" >&2; exit 99 ;;\n'
        "esac\n"
    )
    make_shim.chmod(0o755)

    for cmd in (
        ["git", "init", "-q"],
        ["git", "config", "user.email", "fixture@example.invalid"],
        ["git", "config", "user.name", "Fixture"],
        ["git", "add", "-f", "."],
        ["git", "commit", "-qm", "baseline"],
        ["git", "update-ref", "refs/remotes/origin/main", "HEAD"],
    ):
        subprocess.run(cmd, cwd=root, check=True, capture_output=True, timeout=30)
    return root, bindir, calls


def _run_e2e_offline(root: Path, bindir: Path, calls: Path, tmp_path: Path):
    uname = bindir / "uname"
    uname.write_text('#!/bin/sh\nif [ "$*" = "-s" ]; then echo Darwin; '
                     'else exec /usr/bin/uname "$@"; fi\n')
    uname.chmod(0o755)
    env = {
        **os.environ,
        "PATH": f"{bindir}{os.pathsep}{os.environ['PATH']}",
        "MAKE_CALLS": str(calls),
        "GATES_TMPDIR": str(tmp_path / "gate-logs"),
    }
    env.pop("GATES_LIB_ONLY", None)
    return subprocess.run(
        ["bash", str(root / "tools" / "gates.sh"), "e2e-offline"],
        cwd=root,
        env=env,
        text=True,
        capture_output=True,
        timeout=60,
    )


def test_observer_surfaces_registry_keeps_e2e_dialog_text_entries():
    entries = {
        line.strip()
        for line in SURFACES.read_text().splitlines()
        if line.strip() and not line.lstrip().startswith("#")
    }
    assert "SheepShaver/e2e/tests/test_uidump_dialog_text.py" in entries
    assert "SheepShaver/e2e/tests/fixtures/ui-dialog-text-schema.json" in entries


def test_gates_sh_classifies_e2e_offline_as_shared_and_non_building():
    lock_mode = subprocess.run(
        ["bash", "-c", 'source "$1"; gates_host_lock_mode e2e-offline', "fixture", str(GATES)],
        env={**os.environ, "GATES_LIB_ONLY": "1"},
        text=True,
        capture_output=True,
        check=True,
        timeout=30,
    )
    assert lock_mode.stdout.strip() == "shared"

    text = GATES.read_text()
    preflight = text[text.index("# ---- build configuration: refuse BEFORE queueing"):]
    preflight = preflight[: preflight.index("esac")]
    assert "e2e-offline" not in preflight


def test_e2e_offline_passes_for_e2e_and_doc_edits_without_building(tmp_path):
    root, bindir, calls = _init_fixture_repo(tmp_path, with_venv=True)
    (root / "SheepShaver" / "e2e" / "sse2e" / "sample.py").write_text("updated\n")
    (root / "docs" / "guide.md").write_text("updated docs\n")

    res = _run_e2e_offline(root, bindir, calls, tmp_path)
    assert res.returncode == 0, res.stdout + res.stderr
    assert "GATE e2e-test prerequisites: PASS" in res.stdout
    assert "GATE doc gates (links + conflicts + claim references): PASS" in res.stdout
    assert "GATE e2e-test (offline): PASS" in res.stdout
    assert "GATES e2e-offline: PASS (4/4 gates" in res.stdout
    assert [line.split()[-1] for line in calls.read_text().splitlines()] == [
        "e2e-test", "e2e-test-host-integration",
    ]


def test_e2e_offline_missing_venv_is_unmeasured(tmp_path):
    root, bindir, calls = _init_fixture_repo(tmp_path, with_venv=False)
    res = _run_e2e_offline(root, bindir, calls, tmp_path)
    assert res.returncode != 0
    assert "GATE e2e-test prerequisites: UNMEASURED" in res.stdout
    assert "GATES e2e-offline: UNMEASURED" in res.stdout
    assert not calls.exists()


@pytest.mark.parametrize(
    "rel,expected_remedy",
    [
        ("SheepShaver/e2e/tests/test_uidump_dialog_text.py", "tools/gates.sh task-observer"),
        ("SheepShaver/e2e/tests/fixtures/ui-dialog-text-schema.json", "tools/gates.sh task-observer"),
        ("SheepShaver/src/cpu.cpp", "tools/gates.sh task"),
        ("docs/newworld-boot/addresses.tsv", "make -C SheepShaver check-addresses-tsv"),
    ],
)
def test_e2e_offline_refuses_observer_and_out_of_scope_paths(tmp_path, rel, expected_remedy):
    root, bindir, calls = _init_fixture_repo(tmp_path, with_venv=True)
    (root / rel).write_text("changed\n")

    res = _run_e2e_offline(root, bindir, calls, tmp_path)
    assert res.returncode == 2, res.stdout + res.stderr
    assert "REFUSING the e2e-offline tier" in res.stderr
    assert expected_remedy in res.stderr
    assert rel in res.stderr
    assert not calls.exists()
