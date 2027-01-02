#!/usr/bin/env python3
"""ns_nvram_creator_cache -- share the native NVRAM creator across checkouts by CONTENT (#3422 C).

USAGE (SheepShaver/Makefile `NVRAM_CREATOR_BUILD`, run from SheepShaver/):
    python3 tools/ns_nvram_creator_cache.py -- sh -c '<the creator build>'
    python3 tools/ns_nvram_creator_cache.py --key      # print this checkout's key and exit

WHY. The 9.2.2 lanes need SheepStation's release binary (`silicon-sheep --nvram-exec`). Every
worktree rebuilt it: `pnpm vite:build` plus a release `cargo build`, ~76 s with a warm registry.
A shared CARGO_TARGET_DIR would be WRONG: checkouts sit at different commits, so one checkout's
`target/release/silicon-sheep` would overwrite another's and a lane would silently run a creator
built from other sources. This cache is keyed by the creator's inputs instead, so a checkout only
ever receives a binary built from byte-identical inputs.

WHAT IT DOES.
  key   sha256 over: `git ls-files -s` of KEY_PATHSPECS (blob ids = file contents), the toolchain
        identity (rustc -vV, cargo -V, node -v, pnpm -v, the C++ compiler, the macOS SDK), the
        build-affecting environment variables in KEY_ENV, and ~/.cargo/config{,.toml}.
  HIT   copy the cached binary to the ordinary path SheepStation/src-tauri/target/release/
        silicon-sheep (atomic rename) and skip vite and cargo entirely. `pnpm install` is not
        needed for a hit.
  MISS  run the build, then store the result: the entry is written to a temporary directory in
        the cache root and renamed into place, so two checkouts filling one key at once cannot
        expose a partial entry (the loser's rename fails and it discards its copy).
  BYPASS (dirty or untracked input, a redirected cargo target, or no git checkout): build as
        before and store nothing.
  OFF   NS_NVRAM_CREATOR_CACHE=off, or no HOME: build as before.

DIRTY TREES BYPASS rather than hashing the working tree. Plain terms: an edit in progress is
built locally, exactly as before, and never enters the shared cache. Technical: a clean tree
means index == HEAD == working tree for every key path, so the ls-files blob ids ARE the bytes
the build reads; hashing a dirty tree would need to know which untracked or ignored files the
build reads, and getting that wrong would publish a mis-keyed binary to every other checkout.

FRESHNESS (sse2e/native_nvram.py `creator_path()` refuses a creator older than its Rust,
build.rs, or shared C++ NVRAM sources). A hit gives the placed copy a NEW inode with mtime = now.
That is truthful: a hit only happens on a clean tree whose key matched, so the binary was built from
exactly these sources. A later source edit gets a newer mtime and is still refused until
`make nvram-creator` runs again, which then bypasses (dirty) or misses (new key). No change to the
freshness rule needed.

CARGO'S OWN OUTPUT. A hit records the sha256 of the copy it placed in PLACED_MARKER next to it.
Before any build, a file at the output path that still matches that record is removed, so cargo
must emit its own output instead of treating our copy (vouched for by another checkout's build of
the same key, not by this checkout's cargo fingerprints) as current; a file cargo wrote since is
left alone. Measured 2026-11-28: cargo copies (st_nlink == 1) rather than hard-linking on this
host, so the link count cannot tell the two apart, and a removed output makes cargo relink it.
A MISS therefore stores only a file this checkout's cargo produced.

KNOWN LIMIT. Release builds disable `find_sheep_cli`'s `CARGO_MANIFEST_DIR` fallback
(`checkout_sheep_cli_candidate()` returns `None` under `#[cfg(not(any(test, debug_assertions)))]`),
resolving `$NS_SHEEP_CLI`, exe-relative paths (`../../../../SheepShaver/tools/sheep` inside the
checkout holding the copy), and `cwd`. Secondary helper scripts (`volumes::native_hfsplus_script`,
`software_update::script_path`) still compile `env!("CARGO_MANIFEST_DIR")` as an `unwrap_or_else`
when `find_sheep_cli()` returns `None`, though `--nvram-exec` invokes none of them.

CACHE: NS_NVRAM_CREATOR_CACHE=<dir> (default ~/Library/Caches/NewSheep/nvram-creator on macOS,
$XDG_CACHE_HOME or ~/.cache elsewhere), `off` to disable. Keeps the NS_NVRAM_CREATOR_CACHE_KEEP
most recently used entries (default 6, ~one binary each). Clearing it is always safe:
`rm -rf ~/Library/Caches/NewSheep/nvram-creator`.
"""

from __future__ import annotations

import hashlib
import json
import os
import platform
import shutil
import subprocess
import sys
import time
from pathlib import Path

SCHEMA = "nvram-creator-cache/1"
PREFIX = "NATIVE-NVRAM:"
BINARY = "silicon-sheep"
TARGET_REL = Path("SheepStation/src-tauri/target/release") / BINARY
PLACED_MARKER = f".{BINARY}.cache-placed"
DEFAULT_KEEP = 6

# Every file the creator binary is built from. Over-inclusion only costs a miss; omission would
# serve a binary built from different bytes, so test_ns_nvram_creator_cache walks build.rs's C++
# include closure and the Rust include_str!/include_bytes! targets and fails if one falls outside.
#   SheepStation             the whole app tree: src-tauri (Rust, Cargo.toml/lock, build.rs,
#                            tauri.conf.json, icons, capabilities) and the frontend that
#                            `vite build` writes to dist/ and tauri embeds (index.html, src/,
#                            vite config, package.json, pnpm-lock.yaml, patches/, .npmrc).
#   SheepShaver/src/include  plus the nvram_* sources: build.rs compiles the shared C++ owners.
#   docs/newworld-boot/fixtures, SheepShaver/tools/testdata: include_bytes!/include_str! targets.
KEY_PATHSPECS = (
    "SheepStation",
    "SheepShaver/src/include",
    ":(glob)SheepShaver/src/Unix/nvram_*",
    ":(glob)SheepShaver/src/machine/nvram_*",
    "docs/newworld-boot/fixtures",
    "SheepShaver/tools/testdata/hfs-fitted-names.json",
    "SheepShaver/tools/sheeplib/catalog-seed.json",
    "SheepShaver/tools/guest-tools/sheepstation-apps-disc.lock.json",
    "SheepShaver/tools/core/sheep",  # main.rs embeds the launcher via top-level symlink
    # snapshot_state.rs pins the engine's saved-state format with these in its tests. They do not
    # reach the release binary; keying them keeps "every include is keyed" free of exceptions.
    "SheepShaver/src/machine/vm_snapshot.cpp",
    "SheepShaver/tools/fixtures/formats",
)

# Environment that changes what cargo, cc or vite emit. Values enter the key.
KEY_ENV = (
    "RUSTFLAGS", "CARGO_ENCODED_RUSTFLAGS", "RUSTC", "RUSTC_WRAPPER", "RUSTUP_TOOLCHAIN",
    "CARGO_PROFILE_RELEASE_OPT_LEVEL", "CARGO_PROFILE_RELEASE_DEBUG", "CARGO_PROFILE_RELEASE_LTO",
    "CARGO_PROFILE_RELEASE_STRIP", "CARGO_PROFILE_RELEASE_PANIC",
    "CARGO_PROFILE_RELEASE_CODEGEN_UNITS", "CARGO_BUILD_RUSTFLAGS",
    "CC", "CXX", "CFLAGS", "CXXFLAGS", "LDFLAGS", "SDKROOT", "MACOSX_DEPLOYMENT_TARGET",
    "NODE_ENV", "NODE_OPTIONS", "VITE_SILICONSHEEP_UI_TEST",
)
# Environment that moves cargo's output away from TARGET_REL: build as before, cache nothing.
BYPASS_ENV = ("CARGO_TARGET_DIR", "CARGO_BUILD_TARGET", "CARGO_BUILD_TARGET_DIR")


class Bypass(Exception):
    """The cache cannot vouch for this checkout's inputs; build as before."""


def say(message: str) -> None:
    print(f"{PREFIX} {message}", flush=True)


def default_repo() -> Path:
    return Path(__file__).resolve().parents[3]


def cache_root(env: dict) -> Path | None:
    configured = env.get("NS_NVRAM_CREATOR_CACHE", "")
    if configured.lower() in ("off", "0", "no", "false"):
        return None
    if configured:
        return Path(configured).expanduser()
    home = env.get("HOME", "")
    if not home:
        return None  # no user cache directory to share; never guess one
    if sys.platform == "darwin":
        return Path(home) / "Library/Caches/NewSheep/nvram-creator"
    return Path(env.get("XDG_CACHE_HOME") or Path(home) / ".cache") / "NewSheep/nvram-creator"


def run_tool(argv: list[str], cwd: Path | None = None, env: dict | None = None) -> str:
    """One toolchain identity string. A missing tool is part of the identity, not an error."""
    try:
        out = subprocess.run(argv, cwd=cwd, env=env, capture_output=True, text=True, timeout=60)
    except (OSError, subprocess.SubprocessError) as error:
        return f"<unavailable: {type(error).__name__}>"
    return f"rc={out.returncode}\n{out.stdout.strip()}"


def toolchain(repo: Path, env: dict, runner=run_tool) -> dict:
    app = repo / "SheepStation"
    cxx = (env.get("CXX") or "c++").split()
    ident = {
        "rustc": runner(["rustc", "-vV"], app / "src-tauri", env),
        "cargo": runner(["cargo", "-V"], app / "src-tauri", env),
        "node": runner(["node", "-v"], app, env),
        # pnpm runs from the app directory: package.json's packageManager pin selects it.
        "pnpm": runner(["pnpm", "-v"], app, env),
        "cxx": runner([*cxx, "--version"], app, env),
        "host": f"{platform.system()} {platform.machine()}",
    }
    if sys.platform == "darwin":
        ident["sdk"] = runner(["xcrun", "--show-sdk-version"], app, env)
    return ident


def git(repo: Path, *args: str) -> bytes:
    try:
        out = subprocess.run(["git", "-C", str(repo), *args], capture_output=True, timeout=60)
    except subprocess.TimeoutExpired as exc:
        raise Bypass(f"git {args[0]} timed out after {exc.timeout}s") from exc
    if out.returncode != 0:
        raise Bypass(f"git {args[0]} failed: {out.stderr.decode(errors='replace').strip()}")
    return out.stdout


def cargo_config_digest(env: dict) -> dict:
    home = env.get("CARGO_HOME") or (Path(env["HOME"]) / ".cargo" if env.get("HOME") else None)
    digests = {}
    if home:
        for name in ("config", "config.toml"):
            path = Path(home) / name
            if path.is_file():
                digests[name] = hashlib.sha256(path.read_bytes()).hexdigest()
    return digests


def compute_key(repo: Path, env: dict, runner=run_tool) -> tuple[str, dict]:
    """(key, manifest) for a clean checkout; raises Bypass when the inputs cannot be vouched for."""
    for name in BYPASS_ENV:
        if env.get(name):
            raise Bypass(f"{name} is set, so cargo's output is not {TARGET_REL}")
    top = git(repo, "rev-parse", "--show-toplevel").decode().strip()
    if Path(top).resolve() != repo.resolve():
        raise Bypass(f"{repo} is not a checkout root")
    dirty = git(repo, "status", "--porcelain=v1", "-z", "--untracked-files=all", "--",
                *KEY_PATHSPECS)
    if dirty:
        first = dirty.split(b"\0", 1)[0].decode(errors="replace")
        raise Bypass(f"dirty or untracked input: {first.strip()}")
    # vite reads .env files even when .gitignore hides them from the dirty check above.
    envfiles = sorted(p.name for p in (repo / "SheepStation").glob(".env*"))
    if envfiles:
        raise Bypass(f"SheepStation/{envfiles[0]} exists (vite reads it)")
    listing = git(repo, "ls-files", "-s", "-z", "--", *KEY_PATHSPECS)
    if b"SheepStation/src-tauri/Cargo.lock" not in listing:
        raise Bypass("SheepStation/src-tauri/Cargo.lock is not tracked here")
    manifest = {
        "schema": SCHEMA,
        "pathspecs": list(KEY_PATHSPECS),
        "inputs_sha256": hashlib.sha256(listing).hexdigest(),
        "input_files": listing.count(b"\0"),
        "toolchain": toolchain(repo, env, runner),
        "env": {name: env[name] for name in KEY_ENV if name in env},
        "cargo_config": cargo_config_digest(env),
    }
    blob = json.dumps(manifest, sort_keys=True, separators=(",", ":")).encode()
    return hashlib.sha256(blob).hexdigest()[:32], manifest


def file_sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def lookup(entry: Path) -> Path | None:
    """The cached binary when the entry is complete and intact; a damaged entry is dropped."""
    binary, meta = entry / BINARY, entry / "manifest.json"
    if not binary.is_file():
        return None
    try:
        recorded = json.loads(meta.read_text())["binary_sha256"]
        if file_sha256(binary) == recorded:
            return binary
    except (OSError, ValueError, KeyError):
        pass
    shutil.rmtree(entry, ignore_errors=True)
    return None


def place(cached: Path, target: Path) -> None:
    """Install `cached` at `target` as a fresh file whose mtime is now, and record it as ours.

    copyfile (not copy2) so the copy does not inherit the cache entry's older mtime: the
    freshness rule compares this mtime to the Rust sources, and a hit vouches for them.
    """
    target.parent.mkdir(parents=True, exist_ok=True)
    tmp = target.parent / f".{BINARY}.cache-{os.getpid()}"
    shutil.copyfile(cached, tmp)
    os.chmod(tmp, 0o755)
    os.utime(tmp, None)
    (target.parent / PLACED_MARKER).write_text(file_sha256(tmp) + "\n")
    os.replace(tmp, target)


def drop_placed_copy(target: Path) -> None:
    """Remove a copy this script placed (and cargo has not replaced) before cargo builds."""
    marker = target.parent / PLACED_MARKER
    try:
        recorded = marker.read_text().strip()
    except OSError:
        return
    try:
        if target.is_file() and file_sha256(target) == recorded:
            target.unlink()
        marker.unlink()
    except OSError:
        pass


def store(root: Path, key: str, manifest: dict, built: Path) -> bool:
    """Publish `built` under `key` with one directory rename; False when another writer won."""
    root.mkdir(parents=True, exist_ok=True)
    tmp = root / f".tmp-{key}-{os.getpid()}-{time.monotonic_ns()}"
    tmp.mkdir()
    try:
        shutil.copyfile(built, tmp / BINARY)
        os.chmod(tmp / BINARY, 0o755)
        record = dict(manifest, key=key, binary_sha256=file_sha256(tmp / BINARY),
                      stored_at=time.strftime("%Y-%m-%dT%H:%M:%S%z"))
        (tmp / "manifest.json").write_text(json.dumps(record, indent=1, sort_keys=True) + "\n")
        try:
            os.rename(tmp, root / key)
        except OSError:
            return False  # a concurrent checkout published the same key first
        return True
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def prune(root: Path, keep: int) -> None:
    """Keep the `keep` most recently used entries; drop temp dirs older than a day."""
    now = time.time()
    entries = []
    for child in root.iterdir():
        if not child.is_dir():
            continue
        if child.name.startswith(".tmp-"):
            if now - child.stat().st_mtime > 86400:
                shutil.rmtree(child, ignore_errors=True)
            continue
        entries.append(child)
    entries.sort(key=lambda p: p.stat().st_mtime, reverse=True)
    for stale in entries[keep:]:
        shutil.rmtree(stale, ignore_errors=True)


def node_modules_matches_lock(repo: Path) -> bool:
    """pnpm keeps a copy of the lockfile it installed from; a mismatch means a stale install."""
    app = repo / "SheepStation"
    try:
        return (app / "node_modules/.pnpm/lock.yaml").read_bytes() == (app / "pnpm-lock.yaml").read_bytes()
    except OSError:
        return False


def main(argv: list[str] | None = None, env: dict | None = None, runner=run_tool) -> int:
    argv = list(sys.argv[1:] if argv is None else argv)
    env = dict(os.environ if env is None else env)
    repo = default_repo()
    if argv[:1] == ["--repo"]:
        repo, argv = Path(argv[1]), argv[2:]
    if argv[:1] == ["--key"]:
        try:
            print(compute_key(repo, env, runner)[0])
            return 0
        except Bypass as why:
            print(f"bypass: {why}", file=sys.stderr)
            return 1
    if argv[:1] == ["--"]:
        argv = argv[1:]
    if not argv:
        print("usage: ns_nvram_creator_cache.py [--repo DIR] (--key | -- BUILD...)", file=sys.stderr)
        return 2
    target = repo / TARGET_REL

    def build() -> int:
        drop_placed_copy(target)
        # Intentionally unbounded: runs arbitrary caller-supplied build commands
        # (pnpm/cargo/make), so timeouts are owned by the caller or outer CI job.
        return subprocess.call(argv)

    root = cache_root(env)
    if root is None:
        say("creator cache OFF, building")
        return build()
    try:
        key, manifest = compute_key(repo, env, runner)
    except Bypass as why:
        say(f"creator cache BYPASS ({why}), building")
        return build()
    entry = root / key
    cached = lookup(entry)
    if cached is not None:
        place(cached, target)
        os.utime(entry, None)  # recency for prune()
        say(f"creator cache HIT {key}")
        return 0
    say(f"creator cache MISS {key}, building")
    status = build()
    if status != 0:
        return status
    # Store only what this build provably produced from these inputs.
    if not target.is_file():
        say(f"creator cache: build left no {TARGET_REL}; not cached")
        return 0
    if not node_modules_matches_lock(repo):
        say("creator cache: SheepStation/node_modules was not installed from this "
            "pnpm-lock.yaml (run pnpm install --frozen-lockfile); not cached")
        return 0
    try:
        if compute_key(repo, env, runner)[0] != key:
            say("creator cache: inputs changed during the build; not cached")
            return 0
    except Bypass as why:
        say(f"creator cache: inputs changed during the build ({why}); not cached")
        return 0
    try:
        stored = store(root, key, manifest, target)
        prune(root, int(env.get("NS_NVRAM_CREATOR_CACHE_KEEP") or DEFAULT_KEEP))
    except (OSError, ValueError) as error:
        say(f"creator cache: could not store {key} ({error}); the build itself succeeded")
        return 0
    say(f"creator cache stored {key}" if stored else f"creator cache {key} already stored")
    return 0


if __name__ == "__main__":
    sys.exit(main())
