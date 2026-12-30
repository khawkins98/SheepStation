"""Layer-1 binding to the shared Rust guest-driving logic (#343).

``SheepStation/driver-ffi`` is the only implementation. ``make -C SheepShaver driver-lib`` builds
it, and every target that uses the e2e venv does so first. ``NS_SHARED_DRIVER_LIB`` names another
build to use instead, for comparing two versions. There is no fallback: a missing, stale or
unloadable library is an error about the harness and never a finding about the guest.
"""
from __future__ import annotations

import ctypes
import functools
import json
import os
import sys
from pathlib import Path
from typing import Any

ENV = "NS_SHARED_DRIVER_LIB"
APP = Path(__file__).resolve().parents[3] / "SheepStation"
DEFAULT_LIB = APP / "src-tauri/target/release" / (
    "libsheepstation_driver_ffi." + ("dylib" if sys.platform == "darwin" else "so")
)
REMEDY = "run: make -C SheepShaver driver-lib"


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
        raise SharedDriverError(f"{path}: {exc}") from exc
    return lib


@functools.lru_cache(maxsize=None)
def _built() -> str:
    """The library from this checkout, refused if its Rust sources changed after it was built.

    Checked once per process. It covers the driver sources and not their dependencies, which
    Cargo tracks each time the make target runs.
    """
    if not DEFAULT_LIB.is_file():
        raise SharedDriverError(f"{DEFAULT_LIB} is missing; {REMEDY}")
    built = DEFAULT_LIB.stat().st_mtime
    for source in (*APP.glob("core/src/driver/**/*.rs"), *APP.glob("driver-ffi/src/**/*.rs")):
        if source.stat().st_mtime > built:
            raise SharedDriverError(f"{DEFAULT_LIB} is older than {source}; {REMEDY}")
    return str(DEFAULT_LIB)


def require() -> ctypes.CDLL:
    """Load the library, or raise. Call it before pressing a button that a refusal would leave down."""
    return _load(os.environ.get(ENV) or _built())


def call(op: str, **args: Any) -> dict[str, Any]:
    lib = require()
    ptr = lib.ns_driver_call(json.dumps({"op": op, **args}).encode("utf-8"))
    try:
        reply = json.loads(ctypes.string_at(ptr))
    finally:
        lib.ns_driver_free(ptr)
    if "error" in reply:
        raise SharedDriverError(reply["error"])
    return reply
