"""Resolve the developer dumps root: where evidence runs, captures and ROM dumps live (#3646).

WHY (technical): tools, harness defaults and docs used to hardcode the maintainer's
shared dumps folder under /Users/Shared. On any other machine that path names nothing (or a folder the
user cannot write), so a tool either read an empty tree and reported a vacuous result, or failed
to write its evidence. This module is the ONE place that decides the location; every tool asks
it instead of naming a path.
WHY (plain): a fresh clone on another Mac gets a working, private dumps folder, and the
maintainer keeps the old one through a one-time setting.

Resolution order (first hit wins):
  1. $NS_DUMPS_DIR                                  -> source "env"
  2. ~/.config/sheep/assets.toml, table [dirs], key `dumps`  -> source "config"
     (the same per-user file that holds [paths] asset overrides; see assets.toml's header)
  3. ~/Library/Application Support/SheepStation-dev/dumps   -> source "default"

Deliberate limits:
  * There is NO fallback to /Users/Shared/... . A machine that wants it must say so (env or
    config); a silent fallback would let a tool read or write another user's shared tree.
  * Only the caller decides whether to create the folder (`create=True`). Read-only tools
    (trim, manifest, census) and `sheep doctor` never create it, so asking where dumps
    go has no side effect.
  * Both values are normalised the same way: surrounding whitespace stripped (a blank value
    is "not set"), `~` / `~user` expanded, and the result taken as a Path (so a trailing slash
    is dropped). The shell wrapper calls this module rather than re-implementing any of it.

Shell callers: `python3 SheepShaver/tools/sheeplib/dumps.py` prints the resolved path, and
`SheepShaver/tools/ns-dumps-root.sh` wraps that for `source`-ing.
"""

from __future__ import annotations

import os
import sys
import tomllib
from dataclasses import dataclass
from pathlib import Path

ENV_VAR = "NS_DUMPS_DIR"
CONFIG_TABLE = "dirs"
CONFIG_KEY = "dumps"

SOURCE_ENV = "env"
SOURCE_CONFIG = "config"
SOURCE_DEFAULT = "default"


class DumpsConfigError(RuntimeError):
    """The user config exists but cannot be read, or names an unusable value."""


@dataclass(frozen=True)
class DumpsRoot:
    path: Path
    source: str        # one of SOURCE_ENV / SOURCE_CONFIG / SOURCE_DEFAULT
    origin: str        # human-readable: "$NS_DUMPS_DIR", the config file + key, or "default"


def user_config_path() -> Path:
    """~/.config/sheep/assets.toml, evaluated at call time so a test's HOME is honoured.

    Mirrors sheeplib.assets.USER_CONFIG_PATH (which is fixed at import); a test pins the two to
    the same relative location so they cannot drift apart."""
    return Path.home() / ".config" / "sheep" / "assets.toml"


def default_root() -> Path:
    return Path.home() / "Library" / "Application Support" / "SheepStation-dev" / "dumps"


def _config_value(config: Path) -> str | None:
    if not config.exists():
        return None
    try:
        with config.open("rb") as fh:
            raw = tomllib.load(fh)
    except (OSError, tomllib.TOMLDecodeError) as exc:
        raise DumpsConfigError(f"cannot read {config}: {exc}") from exc
    table = raw.get(CONFIG_TABLE)
    if table is None:
        return None
    if not isinstance(table, dict):
        raise DumpsConfigError(f"[{CONFIG_TABLE}] in {config} is not a table")
    value = table.get(CONFIG_KEY)
    if value is None:
        return None
    if not isinstance(value, str) or not value.strip():
        raise DumpsConfigError(f"[{CONFIG_TABLE}] {CONFIG_KEY} in {config} must be a non-empty "
                               "path string")
    return value


def resolve(*, config: Path | None = None) -> DumpsRoot:
    """Where dumps go, and why. Never touches the filesystem except to read the config."""
    env = os.environ.get(ENV_VAR, "").strip()
    if env:
        return DumpsRoot(Path(env).expanduser(), SOURCE_ENV, f"${ENV_VAR}")
    config = config or user_config_path()
    value = _config_value(config)
    if value is not None:
        return DumpsRoot(Path(value.strip()).expanduser(), SOURCE_CONFIG,
                         f"{config} [{CONFIG_TABLE}] {CONFIG_KEY}")
    return DumpsRoot(default_root(), SOURCE_DEFAULT, "default")


def dumps_root(*, create: bool = False, config: Path | None = None) -> Path:
    """The resolved dumps root. `create=True` makes it (and parents) for a writer."""
    root = resolve(config=config).path
    if create:
        root.mkdir(parents=True, exist_ok=True)
    return root


SCOPE_DEV = "dev"


def doctor_check():
    """`sheep doctor`'s report line: the resolved root, its source, and exists/writable.

    WARN, never FAIL, under its own [dev] scope: dumps hold evidence from diagnostic runs, and no
    boot or test tier needs them, so a missing folder must not turn a newcomer's doctor red. It
    never creates the folder; a writer creates it on first use (dumps_root(create=True))."""
    from sheeplib.preflight import OK, WARN, Check
    how = (f"set ${ENV_VAR}=/path, or add `[{CONFIG_TABLE}] {CONFIG_KEY} = \"/path\"` to "
           f"{user_config_path()}")
    try:
        res = resolve()
    except DumpsConfigError as exc:
        return Check("dumps-root", WARN, str(exc), "fix that file, or " + how, scope=SCOPE_DEV)
    where = f"{res.path} [{res.source}: {res.origin}]" if res.source != SOURCE_DEFAULT \
        else f"{res.path} [default]"
    if not res.path.exists():
        if res.source == SOURCE_DEFAULT:
            return Check("dumps-root", OK, f"{where}; not created yet (made on first write)",
                         scope=SCOPE_DEV)
        return Check("dumps-root", WARN, f"{where}; does not exist",
                     f"create it, or point {ENV_VAR} / the config key elsewhere", scope=SCOPE_DEV)
    if not res.path.is_dir():
        return Check("dumps-root", WARN, f"{where}; exists but is not a directory", how,
                     scope=SCOPE_DEV)
    if not os.access(res.path, os.W_OK | os.X_OK):
        return Check("dumps-root", WARN, f"{where}; exists but is not writable by this user",
                     "fix its permissions, or " + how, scope=SCOPE_DEV)
    return Check("dumps-root", OK, f"{where}; exists, writable", scope=SCOPE_DEV)


def main(argv: list[str] | None = None) -> int:
    """CLI for shell callers: print the root (`--create` makes it; `--source` adds the source)."""
    args = list(sys.argv[1:] if argv is None else argv)
    unknown = [a for a in args if a not in ("--create", "--source")]
    if unknown:
        print(f"usage: dumps.py [--create] [--source]; unknown {unknown}", file=sys.stderr)
        return 2
    try:
        res = resolve()
        if "--create" in args:
            res.path.mkdir(parents=True, exist_ok=True)
    except (DumpsConfigError, OSError) as exc:
        print(f"dumps root: {exc}", file=sys.stderr)
        return 1
    print(f"{res.path}\t{res.source}" if "--source" in args else res.path)
    return 0


if __name__ == "__main__":
    sys.exit(main())
