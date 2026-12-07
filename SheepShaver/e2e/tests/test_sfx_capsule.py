import json

import pytest

from sse2e import sfx_capsule


class FakeClient:
    def __init__(self, replies):
        self.replies = iter(replies)
        self.calls = []

    def invoke_get_string(self, method):
        self.calls.append(("get", method))
        return json.dumps(next(self.replies))

    def invoke_int32(self, method, value):
        self.calls.append(("int", method, value))


def test_arm_waits_for_a_new_applied_epoch(monkeypatch):
    client = FakeClient([
        {"requested_epoch": 2, "applied_epoch": 2, "state": "frozen"},
        {"requested_epoch": 3, "applied_epoch": 2, "state": "frozen"},
        {"requested_epoch": 3, "applied_epoch": 3, "state": "armed"},
    ])
    monkeypatch.setattr(sfx_capsule.time, "sleep", lambda _seconds: None)
    result = sfx_capsule.request_and_wait(
        client, sfx_capsule.CAPSULE_ARM, "armed", timeout=1.0)
    assert result["applied_epoch"] == 3
    assert ("int", sfx_capsule.METHOD_SFX_CAPSULE_CONTROL,
            sfx_capsule.CAPSULE_ARM) in client.calls


def test_request_fails_closed_when_epoch_never_applies(monkeypatch):
    client = FakeClient([
        {"requested_epoch": 7, "applied_epoch": 7, "state": "armed"},
        {"requested_epoch": 8, "applied_epoch": 7, "state": "armed"},
    ])
    ticks = iter((0.0, 0.1, 2.0))
    monkeypatch.setattr(sfx_capsule.time, "monotonic", lambda: next(ticks))
    monkeypatch.setattr(sfx_capsule.time, "sleep", lambda _seconds: None)
    with pytest.raises(sfx_capsule.RpcError, match="not applied"):
        sfx_capsule.request_and_wait(
            client, sfx_capsule.CAPSULE_FREEZE, "frozen", timeout=1.0)
