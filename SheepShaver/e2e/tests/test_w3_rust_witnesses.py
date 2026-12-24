"""The W3 Rust witnesses must each actually run in the Cargo workspace."""

import subprocess

import pytest

import run_sheepstation_w3_qualification as w3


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
def test_rust_witness_counts_every_target(monkeypatch, counts, rc, accepted):
    name = "vm::tests::adapter"

    def run(argv, **kwargs):
        assert "--workspace" in argv and "--exact" in argv and name in argv
        stdout = "".join(f"test result: ok. {n} passed; 0 failed; 0 ignored\n" for n in counts)
        return subprocess.CompletedProcess(argv, rc, stdout, "")

    monkeypatch.setattr(w3.subprocess, "run", run)
    if accepted:
        assert w3._run_rust_witness(name) == 1
    else:
        with pytest.raises(RuntimeError, match="expected one pass"):
            w3._run_rust_witness(name)
