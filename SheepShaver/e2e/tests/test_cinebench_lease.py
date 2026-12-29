"""CINEBENCH may drive only the process tree that published its bound lease."""
from pathlib import Path
from types import SimpleNamespace

import pytest

import run_cinebench_ab as cine
from test_newworld_benchmark import owned_slot


def test_cinebench_rejects_replaced_lease(owned_slot, monkeypatch):
    runner, proc, fields, processes, publish = owned_slot
    monkeypatch.setattr(cine.session, "_host_processes", lambda: processes)
    guard = cine.bind_run(proc, 100, Path(fields["binary"]), runner.label)
    assert guard.invocation_pid == proc.pid and guard.identity.emulator_pid == 103
    def capture():
        fields["start"] = "101"
        publish()

    client = cine.session.LeaseBoundClient(
        guard, SimpleNamespace(capture=capture, key=lambda *_: pytest.fail("replacement received input")))
    with pytest.raises(cine.session.LifecycleLeaseError, match="rolled over"):
        client.capture()
    with pytest.raises(cine.session.LifecycleLeaseError, match="rolled over"):
        client.key("enter")
