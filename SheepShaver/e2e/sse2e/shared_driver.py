"""Layer-1 binding to the shared Rust guest-driving logic (#343).

Loaded only when ``NS_SHARED_DRIVER_LIB`` names the library built from
``SheepStation/driver-ffi``. A named library that cannot load is an error, never a silent
fall back to the Python version: a run must know which one it used.
"""
from __future__ import annotations

import ctypes
import functools
import json
import os
from typing import Any

ENV = "NS_SHARED_DRIVER_LIB"


class SharedDriverError(RuntimeError):
    """The library is unusable or was called wrongly. Never a finding about the guest."""


@functools.lru_cache(maxsize=None)
def _load(path: str) -> ctypes.CDLL:
    try:
        lib = ctypes.CDLL(path)
        lib.ns_driver_call.argtypes = [ctypes.c_char_p]
        lib.ns_driver_call.restype = ctypes.c_void_p
        lib.ns_driver_free.argtypes = [ctypes.c_void_p]
        lib.ns_driver_free.restype = None
    except (OSError, AttributeError) as exc:
        raise SharedDriverError(f"{ENV}={path}: {exc}") from exc
    return lib


def enabled() -> bool:
    return bool(os.environ.get(ENV))


def call(op: str, **args: Any) -> dict[str, Any]:
    path = os.environ.get(ENV)
    if not path:
        raise SharedDriverError(f"{ENV} is not set")
    lib = _load(path)
    ptr = lib.ns_driver_call(json.dumps({"op": op, **args}).encode("utf-8"))
    try:
        reply = json.loads(ctypes.string_at(ptr))
    finally:
        lib.ns_driver_free(ptr)
    if "error" in reply:
        raise SharedDriverError(reply["error"])
    return reply
