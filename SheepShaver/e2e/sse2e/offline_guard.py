"""Refuse real guest launches from the offline e2e unit suite.

WHY (technical): ``make e2e-test`` runs runner ``main()`` functions with their launch seams
monkeypatched. A monkeypatch lives in one interpreter: a runner that re-executes itself (the
native NVRAM creator wrap, #2759) or any helper that shells out sheds it, and on an asset-rich
host with a built emulator the child then boots a REAL guest. That happened in 2026-10. The
``NS_NVRAM_CREATOR`` fixture in ``tests/conftest.py`` closed that one route only.

WHY (plain): an offline test must never start a Mac. If one tries, it should fail loudly and at
once, not spend six minutes booting on a shared host and contend with other agents' leases.

How: when ``NS_E2E_OFFLINE=1`` is in the environment, ``install()`` wraps
``subprocess.Popen._execute_child`` (the single spawn point under ``run``/``Popen``/
``check_output``) and refuses an argv that would reach a real guest or slot tool. The pytest
conftest sets the variable and installs the hook; ``sse2e/__init__`` installs it in any child
process that imports the harness, which every runner does, so a re-executed runner is covered
too.

Scope, deliberately limited:
  * ``NS_E2E_OFFLINE`` is set only by ``SheepShaver/e2e/tests/conftest.py``. No ``make e2e-*``
    live target sets it (``tests/test_offline_guard.py`` pins that), so live lanes never see the
    hook.
  * A launch is "real" when its program resolves outside a temporary directory, or inside a
    recognizable NewSheep checkout even when that checkout itself lives under a temporary root
    (#2869). Tests build stubs under ``tmp_path``; those pass. The real slot wrapper ``ss-slot-boot.sh`` is allowed
    when ``--binary`` (or ``NS_SLOT_BINARY`` in the child env) names such a stub, because that
    is how the slot-protocol tests drive the production wrapper without a guest, and in its
    non-launching ``--print-resolved``/``--dry-run`` modes.
  * Only the PROGRAM is judged (argv[0], looking through shells, ``python``, ``env``-style
    pass-through wrappers and ``ns-boot-lock.sh ... --``). An argument naming a real binary,
    as ``otool -L``/``codesign``/``shasum`` do, is inspection, not a launch.
  * It does NOT see ``os.exec*``/``os.posix_spawn`` called directly, a child that does not import
    ``sse2e`` (e.g. a shell script that launches the emulator itself), or a real binary copied
    into a temporary directory. It is a tripwire for the classes seen so far, not a sandbox.
"""
from __future__ import annotations

import inspect
import os
import shlex
import shutil
import subprocess
import tempfile
from pathlib import Path
from typing import Iterable, Mapping, Optional

ENV = "NS_E2E_OFFLINE"
REFUSAL_PREFIX = "OFFLINE-GUARD"

# Programs that run a guest, a slot boot, or reap other agents' slots.
GUEST_PROGRAMS = frozenset({
    "SheepShaver", "SheepStation", "silicon-sheep", "qemu-system-ppc", "qemu-system-ppc64",
    "ss-slot-boot.sh", "ss-reap.sh", "qemu-rig.sh",
})
# ss-slot-boot.sh modes that render the resolved record and exit before any lease or launch
# (ss-slot-boot.sh: `--print-resolved` exits after printing; `--dry-run` takes no slot and
# never starts the binary). Tests read profiles through these.
SLOT_NON_LAUNCH_FLAGS = frozenset({"--print-resolved", "--dry-run", "--help", "-h"})
# `sheep` subcommands that boot or reap; doctor/preflight/resolve/... stay allowed.
SHEEP_LAUNCH_SUBCOMMANDS = frozenset({"boot", "baseline", "reap"})
# `make` targets that are offline (everything else named e2e* boots a guest).
OFFLINE_MAKE_TARGETS = frozenset({"e2e-test", "e2e-test-host-integration", "e2e-setup"})


class OfflineLaunchRefused(RuntimeError):
    """An offline e2e test tried to start a real guest or slot tool."""


def _temp_roots() -> list[str]:
    roots = {tempfile.gettempdir(), "/tmp", "/var/folders"}
    return sorted({os.path.realpath(r) for r in roots} | roots)


def _token(value) -> str:
    if isinstance(value, bytes):
        return value.decode(errors="replace")
    return os.fspath(value) if isinstance(value, os.PathLike) else str(value)


def _resolve(token: str, cwd: Optional[str], env: Optional[Mapping]) -> Optional[str]:
    """Absolute real path of a program token, or None when it cannot be run at all."""
    if "/" in token:
        path = Path(token)
        if not path.is_absolute():
            path = Path(cwd or os.getcwd()) / path
    else:
        search = (env or os.environ).get("PATH")
        found = shutil.which(token, path=search)
        if found is None:
            return None
        path = Path(found)
    return os.path.realpath(path) if path.exists() else None


def _is_stub(token: str, cwd: Optional[str], env: Optional[Mapping]) -> bool:
    """True when the program is a test stub under a temp dir or does not exist (cannot run)."""
    real = _resolve(token, cwd, env)
    if real is None:
        return True
    # A real checkout can itself live under /tmp. Its tools must not become
    # executable stubs merely because of the checkout's parent directory: an
    # isolated gate checkout under /tmp ran the real ss-slot-boot.sh, a real
    # `sheep boot` and `ss-reap.sh --all` this way (#2869). Require repository
    # markers so ordinary temporary test stubs still work. `.exists()` admits a
    # worktree's `.git` file. Limit: a real binary copied or renamed outside any
    # checkout under a temp root is still classed as a stub; this is a test
    # harness policy, not a security boundary.
    for parent in Path(real).parents:
        if ((parent / ".git").exists() and
                (parent / "SheepShaver/src/rsrc_patches.cpp").is_file() and
                (parent / "SheepShaver/tools/sheep").is_file()):
            return False
    return any(real == root or real.startswith(root.rstrip("/") + "/") for root in _temp_roots())


def _option(tokens: list[str], name: str) -> Optional[str]:
    for i, tok in enumerate(tokens):
        if tok == name and i + 1 < len(tokens):
            return tokens[i + 1]
        if tok.startswith(name + "="):
            return tok.split("=", 1)[1]
    return None


# Programs that only run what follows them. The guard looks through them to the real program.
SHELLS = frozenset({"sh", "bash", "zsh", "dash", "ksh"})
PASSTHROUGH = frozenset({"env", "nohup", "caffeinate", "time", "exec", "arch", "nice",
                         "timeout", "gtimeout", "stdbuf", "sudo"})
_SHELL_SEPARATORS = frozenset({"&&", "||", ";", "|", "&", "(", ")", "{", "}"})


def _is_python(base: str) -> bool:
    return base == "python" or base.startswith("python3") or base == "Python"


def _judge_program(tokens: list[str], cwd, env, depth: int = 0) -> Optional[str]:
    """Judge the PROGRAM that ``tokens`` executes: argv[0], looking through interpreters,
    pass-through wrappers and the boot-lock wrapper. Arguments are NOT programs: `otool -L
    <real SheepShaver>` or `shasum <real binary>` inspects a binary and is allowed (#2777
    regression: the doctor readiness checks run exactly that in a built tree)."""
    if not tokens or depth > 8:
        return None
    tok, rest = tokens[0], tokens[1:]
    base = os.path.basename(tok)
    if base in SHELLS:
        i = 0
        while i < len(rest) and rest[i].startswith("-"):
            if rest[i] == "-c" and i + 1 < len(rest):
                return _judge_shell_string(rest[i + 1], cwd, env, depth + 1)
            i += 1
        return _judge_program(rest[i:], cwd, env, depth + 1)
    if _is_python(base):
        i = 0
        while i < len(rest) and rest[i].startswith("-"):
            if rest[i] in ("-c", "-m"):
                return None  # inline code or a module: not a program path this guard judges
            i += 1
        return _judge_program(rest[i:], cwd, env, depth + 1)
    if base in PASSTHROUGH:
        i = 0
        while i < len(rest) and (rest[i].startswith("-") or
                                 (base == "env" and "=" in rest[i]) or
                                 (base in ("timeout", "gtimeout") and rest[i][:1].isdigit())):
            i += 1
        return _judge_program(rest[i:], cwd, env, depth + 1)
    if base == "ns-boot-lock.sh" and "--" in rest:
        return _judge_program(rest[rest.index("--") + 1:], cwd, env, depth + 1)
    if base in GUEST_PROGRAMS:
        if _is_stub(tok, cwd, env):
            return None
        if base == "ss-slot-boot.sh":
            if any(t.split("=", 1)[0] in SLOT_NON_LAUNCH_FLAGS for t in rest):
                return None
            binary = _option(rest, "--binary") or (env or {}).get("NS_SLOT_BINARY")
            if binary and _is_stub(binary, cwd, env):
                return None
        return f"{base} resolves to a real program ({_resolve(tok, cwd, env)})"
    if base == "sheep" and rest and rest[0] in SHEEP_LAUNCH_SUBCOMMANDS:
        if _is_stub(tok, cwd, env):
            return None
        binary = _option(rest, "--binary")
        if binary and _is_stub(binary, cwd, env):
            return None
        return f"`sheep {rest[0]}` would launch or reap real slots"
    if base in ("make", "gmake"):
        for target in rest:
            if (target.startswith("e2e") and not target.startswith("-")
                    and "=" not in target and target not in OFFLINE_MAKE_TARGETS):
                return f"`make {target}` is a live e2e target"
    return None


def _judge_shell_string(text: str, cwd, env, depth: int) -> Optional[str]:
    """Judge the first word of every command in a shell string (`a && b; c | d`)."""
    try:
        lexer = shlex.shlex(text, posix=True, punctuation_chars=True)
        lexer.whitespace_split = True
        tokens = list(lexer)
    except ValueError:
        tokens = text.split()
    command: list[str] = []
    for tok in [*tokens, ";"]:
        if tok in _SHELL_SEPARATORS:
            reason = _judge_program(command, cwd, env, depth)
            if reason is not None:
                return reason
            command = []
        else:
            command.append(tok)
    return None


def real_launch_reason(args, *, executable=None, cwd=None, env: Optional[Mapping] = None,
                       shell: bool = False) -> Optional[str]:
    """Why this spawn would reach a real guest/slot tool, or None when it would not.

    Only the program being executed counts (see _judge_program). An argument that merely
    names a real binary, as `otool -L`, `file`, `codesign`, `shasum`, `nm`, `strings` or `lipo`
    do, is not a launch."""
    cwd = _token(cwd) if cwd is not None else None
    if isinstance(args, (str, bytes, os.PathLike)):
        text = _token(args)
        if shell:
            return _judge_shell_string(text, cwd, env, 0)
        tokens = [text]
    else:
        tokens = [_token(a) for a in args]
    if executable is not None:
        # Popen(executable=X) runs X with argv as given; X is the program.
        tokens = [_token(executable), *tokens[1:]]
    return _judge_program(tokens, cwd, env)


def check(args, **kwargs) -> None:
    reason = real_launch_reason(args, **kwargs)
    if reason is not None:
        raise OfflineLaunchRefused(
            f"{REFUSAL_PREFIX}: {ENV}=1 (offline e2e unit suite) refused a real launch: {reason}. "
            f"argv={args!r}. Stub the launch seam or point it at a tmp_path stub.")


_ORIGINAL = None


def installed() -> bool:
    return _ORIGINAL is not None


def install() -> None:
    """Wrap Popen's spawn point. Idempotent; a no-op unless NS_E2E_OFFLINE=1."""
    global _ORIGINAL
    if _ORIGINAL is not None or os.environ.get(ENV) != "1":
        return
    original = subprocess.Popen._execute_child
    signature = inspect.signature(original)

    def _guarded(self, *a, **k):
        # Re-read the switch on every spawn: a test that clears NS_E2E_OFFLINE (the
        # guard's own tests) gets the real behaviour back without reloading modules.
        if os.environ.get(ENV) == "1":
            bound = signature.bind(self, *a, **k).arguments
            check(bound.get("args"), executable=bound.get("executable"), cwd=bound.get("cwd"),
                  env=bound.get("env"), shell=bool(bound.get("shell")))
        return original(self, *a, **k)

    _ORIGINAL = original
    subprocess.Popen._execute_child = _guarded


def uninstall() -> None:
    global _ORIGINAL
    if _ORIGINAL is not None:
        subprocess.Popen._execute_child = _ORIGINAL
        _ORIGINAL = None


def refuse_if_offline(argv: Iterable, *, env: Optional[Mapping] = None) -> None:
    """Explicit check for launch chokepoints, independent of the Popen hook."""
    if os.environ.get(ENV) == "1":
        check(list(argv), env=env)
