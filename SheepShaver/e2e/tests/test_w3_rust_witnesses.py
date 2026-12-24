"""The W3 Rust witnesses must each actually run in the Cargo workspace."""

import subprocess

import pytest

from sse2e import rust_witness


@pytest.mark.parametrize(
    "counts,rc,accepted",
    [
        ([0, 0, 1, 0], 0, True),
        ([1, 0, 0, 0], 0, True),
        ([0, 0], 0, False),
        ([1, 1], 0, False),
        ([1, 0], 101, False),
    ],
)
def test_rust_witness_counts_every_target(monkeypatch, tmp_path, counts, rc, accepted):
    name = "vm::tests::adapter"

    def run(argv, **kwargs):
        assert kwargs["cwd"] == tmp_path / "SheepStation" / "src-tauri"
        assert "--workspace" in argv and "--exact" in argv and name in argv
        stdout = "".join(f"test result: ok. {n} passed; 0 failed; 0 ignored\n" for n in counts)
        return subprocess.CompletedProcess(argv, rc, stdout, "")

    monkeypatch.setattr(rust_witness.subprocess, "run", run)
    if accepted:
        assert rust_witness.run_rust_witness(tmp_path, name) == 1
    else:
        with pytest.raises(RuntimeError, match="expected one pass"):
            rust_witness.run_rust_witness(tmp_path, name)
