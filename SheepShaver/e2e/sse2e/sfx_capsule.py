"""Fail-closed control for the coherent Deus Ex SFX postmortem capsule."""
from __future__ import annotations

import json
import time

from .rpc import (
    METHOD_GET_SFX_CAPSULE,
    METHOD_SFX_CAPSULE_CONTROL,
    RpcClient,
    RpcError,
)


CAPSULE_ARM = 1
CAPSULE_FREEZE = 2


def read(client: RpcClient) -> dict:
    value = json.loads(client.invoke_get_string(METHOD_GET_SFX_CAPSULE))
    if not isinstance(value, dict):
        raise RpcError("SFX capsule reply was not an object")
    return value


def request_and_wait(client: RpcClient, action: int, state: str,
                     timeout: float = 5.0) -> dict:
    before = read(client)
    prior = int(before.get("applied_epoch", 0))
    client.invoke_int32(METHOD_SFX_CAPSULE_CONTROL, action)
    deadline = time.monotonic() + timeout
    last = before
    while time.monotonic() < deadline:
        last = read(client)
        requested = int(last.get("requested_epoch", 0))
        applied = int(last.get("applied_epoch", 0))
        if requested > prior and requested == applied and last.get("state") == state:
            return last
        time.sleep(0.02)
    raise RpcError(
        f"SFX capsule action {action} was not applied as {state!r}; last={last}")
