import subprocess
import sys
from pathlib import Path

TOOLS = Path(__file__).parents[2] / "tools"
SHEEP = TOOLS / "sheep"
sys.path.insert(0, str(TOOLS))

from sheeplib import catalog  # noqa: E402


def _run(*args):
    return subprocess.run([sys.executable, str(SHEEP), *args],
                          text=True, capture_output=True, timeout=30)


def _an_internet_archive_entry_id() -> str:
    for entry in catalog.load():
        if entry.source == "internet-archive":
            return entry.id
    raise AssertionError("seed manifest has no internet-archive entry to test against")


def test_catalog_resolve_reports_a_clean_error_for_an_unwritable_cache_dir(tmp_path):
    # Same defect class R4 fixed for `sheep stage`: catalog.resolve()'s
    # cache_dir.mkdir() is unguarded and can raise a bare OSError (here,
    # because the cache path already exists as a FILE, not a directory --
    # mkdir(parents=True, exist_ok=True) raises FileExistsError for that).
    # This happens before any network call, so the test stays fully
    # offline and deterministic. Before the fix, cmd_catalog_resolve only
    # caught CatalogError and this reached the user as a raw traceback.
    entry_id = _an_internet_archive_entry_id()
    not_a_dir = tmp_path / "cache-is-actually-a-file"
    not_a_dir.write_text("not a directory")

    result = _run("catalog", "resolve", entry_id, "--cache-dir", str(not_a_dir))

    assert result.returncode == 1
    assert "Traceback" not in result.stderr
    assert result.stderr.strip().startswith("sheep catalog resolve:")
