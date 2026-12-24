"""Native NVRAM for the ordinary Mac OS 9.2.2 e2e lanes: one per-run private device.

Why this exists: since #2759 SheepStation gives every eligible new 9.2.2 Mac a persistent
native NVRAM device (NS_NVRAM_NATIVE_WIRE=1 plus a typed `--nvram-*` handoff). The older
`sheep boot` lanes still booted with the wire off, so they tested a configuration users no
longer get. This module is the one place those lanes turn it on.

Contract (technical):
  * Creation and launch admission belong to the shared Rust creator, `silicon-sheep
    --nvram-exec` (SheepStation/src-tauri/src/nvram_cli.rs). `wrap()` re-runs the whole
    runner as that creator's child, so every launch in one run uses the same device and the
    bundle lease is held continuously. Nothing here writes creation records, Store bytes or
    PRAM values; the engine formats genesis and the guest authors its own defaults.
  * `launch_inputs()` decodes the creator's handoff through `nvram_lane.handoff()` (the same
    validator `make e2e-nvram` uses) and returns the env overlays, the trailing engine
    arguments and the one descriptor `Popen(pass_fds=...)` must keep open.
  * `witness()` is the in-band arm check: ON needs the engine's own
    `[NVRAM-NATIVE-WIRE] OWNER admitted` line in that run's boot log; OFF needs no
    `[NVRAM-NATIVE-WIRE]` line at all. A run whose arm is not proven must not score PASS.
  * `store_witness()` reads the stopped Store with the independent `nvram_storage` decoder.

Plain terms: the lane boots like a brand-new Mac with "Remember PRAM settings" on, and it
refuses to call the run a pass unless the log proves the NVRAM device was really in use.

Deliberate limits: OFF launches are left byte-for-byte as they were (no NS_NVRAM_NATIVE_WIRE=0
overlay), so an OFF run is the legacy lane, not a new variant. The witnesses establish that
the device was admitted and that a valid guest-written bank exists after a clean stop. They do
NOT establish which persistence source the guest reads at startup (disk preferences coexist),
nor anything about Restart, crash or corruption handling; `make e2e-nvram` owns those.
"""
from __future__ import annotations

import argparse
from collections import deque
import os
import re
import subprocess
import sys
from dataclasses import dataclass, field
from pathlib import Path

HANDOFF_ENV = "SHEEP_NVRAM_HANDOFF"
CREATOR_ENV = "NS_NVRAM_CREATOR"
REPO = Path(__file__).resolve().parents[3]
DEFAULT_CREATOR = REPO / "SheepStation/src-tauri/target/release/silicon-sheep"
CREATOR_SOURCES = REPO / "SheepStation/src-tauri"
REMEDY = "run `make -C SheepShaver nvram-creator` (needs pnpm install + Rust), or pass --native-nvram off"
WIRE_TOKEN = "[NVRAM-NATIVE-WIRE]"
OWNER = re.compile(r"\[NVRAM-NATIVE-WIRE\] OWNER admitted generation=(\d+)")
REFUSAL = re.compile(r"\[NVRAM-NATIVE-WIRE\] REFUS")
NATIVE_ARGS = ("--nvram-id", "--nvram-context-sha256", "--nvram-store-dir",
               "--nvram-transition-fd", "--nvram-create-transaction")


class Unavailable(RuntimeError):
    """The native arm cannot be set up here; the lane reports UNMEASURED, never PASS."""


def add_argument(parser: argparse.ArgumentParser, *, default: str = "on",
                 allow_auto: bool = False) -> None:
    choices = ("auto", "on", "off") if allow_auto else ("on", "off")
    parser.add_argument(
        "--native-nvram", choices=choices, default=default,
        help=f"boot with a fresh private native NVRAM device (default: {default}); "
             "off keeps the legacy wire-off launch unchanged")


def resolve_for_profile(mode: str, profile: str) -> str:
    """`auto` = on only for a `*-v0228` profile; explicit on elsewhere is refused.

    The engine admits only the exact v02.28 ROM, so a v02.27 (9.0.1) arm cannot carry
    the device; refusing early names that instead of failing inside the guest boot.
    """
    v0228 = profile.endswith("-v0228")
    if mode == "auto":
        return "on" if v0228 else "off"
    if mode == "on" and not v0228:
        raise ValueError(f"--native-nvram on needs a *-v0228 profile, not {profile}")
    return mode


def caller_owned(trailing: list[str]) -> bool:
    """A caller (e.g. `make e2e-nvram`) already supplied its own typed handoff."""
    return any(token in NATIVE_ARGS for token in trailing)


def wrapped() -> bool:
    return HANDOFF_ENV in os.environ


@dataclass(frozen=True)
class CreatorState:
    """What the freshness rule found: `problem` is None (usable), "missing" or "stale"."""
    path: Path
    problem: str | None = None
    newer: Path | None = None  # the first source newer than the binary, when stale
    overridden: bool = False   # $NS_NVRAM_CREATOR named it, so freshness was not checked

    def message(self) -> str:
        if self.problem == "missing":
            return f"native NVRAM creator {self.path} is missing"
        if self.problem == "stale":
            return f"native NVRAM creator {self.path} is older than {self.newer.name}"
        return f"native NVRAM creator {self.path}"


def build_rs_cpp_inputs(creator_sources: Path) -> list[Path]:
    """Track native dependencies wherever the app or its core library builds them."""
    return [
        source
        for crate in (creator_sources, creator_sources.parent / "core")
        for source in _crate_native_inputs(crate)
    ]


def _crate_native_inputs(creator_sources: Path) -> list[Path]:
    """Follow quoted includes from both shared engine and crate-local translation units."""
    build_rs = creator_sources / "build.rs"
    if not build_rs.is_file():
        return []
    try:
        text = build_rs.read_text(encoding="utf-8", errors="replace")
    except OSError:
        return []
    root_match = re.search(r'Path::new\(\s*"([^"]+)"\s*\)', text)
    cpp_root = creator_sources / (root_match.group(1) if root_match else "../../SheepShaver/src")
    if not cpp_root.is_dir():
        return []
    include_dir = cpp_root / "include"
    start = [
        cpp_root / rel
        for rel in re.findall(r'"((?:Unix|machine|include)/[\w./-]+\.(?:c|cc|cpp|cxx|h|hh|hpp|hxx))"', text)
    ]
    start += [
        cpp_root / "Unix" / header
        for header in re.findall(r'"(nvram_[\w-]+\.(?:h|hh|hpp|hxx))"', text)
    ]
    start += [
        creator_sources / rel
        for rel in re.findall(r'"(src/[\w./-]+\.(?:c|cc|cpp|cxx|m|mm))"', text)
    ]
    seen: set[Path] = set()
    ordered: list[Path] = []
    queue = deque(start)
    while queue:
        candidate = queue.popleft()
        try:
            resolved = candidate.resolve()
        except OSError:
            resolved = candidate
        if resolved in seen or not candidate.is_file():
            continue
        seen.add(resolved)
        ordered.append(candidate)
        try:
            content = candidate.read_text(encoding="utf-8", errors="replace")
        except OSError:
            continue
        for name in re.findall(r'^\s*#\s*include\s+"([^"]+)"', content, re.M):
            for header in (candidate.parent / name, include_dir / name):
                if header.is_file():
                    queue.append(header)
                    break
    return ordered


def creator_source_files(creator_sources: Path = CREATOR_SOURCES) -> list[Path]:
    """Input files whose mtimes determine whether the release creator binary is current."""
    return [
        *creator_sources.glob("src/**/*.rs"),
        *(creator_sources.parent / "core").glob("src/**/*.rs"),
        creator_sources.parent / "core/Cargo.toml",
        creator_sources.parent / "core/build.rs",
        creator_sources / "Cargo.toml",
        creator_sources / "Cargo.lock",
        creator_sources / "build.rs",
        *build_rs_cpp_inputs(creator_sources),
    ]


def creator_state() -> CreatorState:
    """The ONE freshness rule for the release creator, shared by the lanes and `sheep doctor`.

    Why shared: the lanes refuse a missing or stale creator (UNMEASURED), and `sheep doctor`'s
    `nvram-creator` check reports the same verdict before any boot. Two copies of the rule could
    disagree, so a doctor OK could still end in a lane refusal. Plain terms: doctor says "ready"
    only when the lane would accept the same binary.

    Pure: reads file metadata, raises nothing. Staleness compares the binary's mtime with the
    workspace Rust sources, manifests, lockfile, both build scripts and native inputs including
    shared NVRAM headers. It does NOT cover the frontend bundle the release build embeds. An
    $NS_NVRAM_CREATOR override is trusted as given (the caller named that binary on purpose).
    """
    overridden = bool(os.environ.get(CREATOR_ENV))
    path = Path(os.environ.get(CREATOR_ENV) or DEFAULT_CREATOR)
    if not path.is_file() or not os.access(path, os.X_OK):
        return CreatorState(path, "missing", overridden=overridden)
    if not overridden and CREATOR_SOURCES.is_dir():
        built = path.stat().st_mtime
        sources = creator_source_files(CREATOR_SOURCES)
        newer = [p for p in sources if p.is_file() and p.stat().st_mtime > built]
        if newer:
            return CreatorState(path, "stale", newer[0])
    return CreatorState(path, overridden=overridden)


def creator_path() -> Path:
    """The release creator, refused when missing or older than its Rust or shared C++ sources.

    Staleness matters because the creator is the admission authority: a binary built before
    an ownership change would test the old contract while the lane reports the new one.
    """
    state = creator_state()
    if state.problem is not None:
        raise Unavailable(f"{state.message()}; {REMEDY}")
    return state.path


def wrap(argv: list[str], script: Path, bundle_root: Path) -> int:
    """Re-run `script argv` as the shared creator's child, holding one new private device.

    The bundle is a fresh directory under the run's own artifacts (canonical, 0700), so no two
    runs share a device and the stopped bundle stays with the evidence. Returns the child's
    exit code; the creator's own refusal (exit 2, `NVRAM-EXEC: REFUSED`) is returned as-is
    and each caller maps it to its UNMEASURED code via `refused()`.
    """
    creator = creator_path()
    bundle_root.mkdir(parents=True, exist_ok=True)
    bundle = bundle_root / "vm.sheepvm"
    bundle.mkdir(mode=0o700)
    bundle = bundle.resolve()
    command = [str(creator), "--nvram-exec", "--bundle", str(bundle), "--create", "--",
               sys.executable, "-u", str(script), *argv]
    print(f"NATIVE-NVRAM: on; private device bundle={bundle}", flush=True)
    return subprocess.run(command).returncode


def refused(code: int) -> bool:
    return code == 2


@dataclass
class LaunchInputs:
    mode: str
    env: list[str] = field(default_factory=list)
    trailing: list[str] = field(default_factory=list)
    pass_fds: tuple[int, ...] = ()
    device: str | None = None
    bundle: Path | None = None

    def record(self) -> dict:
        return {"mode": self.mode, "device": self.device,
                "bundle": str(self.bundle) if self.bundle else None}


def launch_inputs(mode: str) -> LaunchInputs:
    """Launch overlays for `mode`; ON requires this process to be the creator's child."""
    if mode == "off":
        if wrapped():
            raise Unavailable("native NVRAM handoff present but this run asked for --native-nvram off")
        return LaunchInputs("off")
    if mode != "on":
        raise ValueError(f"unresolved native NVRAM mode {mode!r}")
    if not wrapped():
        raise Unavailable("--native-nvram on without the shared creator's handoff")
    from sse2e.nvram_lane import handoff
    try:
        record = handoff()
    except (ValueError, KeyError, OSError) as exc:
        raise Unavailable(f"invalid native NVRAM handoff: {exc}") from exc
    if record["device"] is None:
        raise Unavailable("the creator handed over a legacy (no-device) launch")
    args = list(record["engine_args"])
    fd = int(args[args.index("--nvram-transition-fd") + 1])
    # #84: parent runner keeps FD_CLOEXEC set; only explicit pass_fds= forwards it.
    try:
        os.set_inheritable(fd, False)
    except OSError:
        pass
    return LaunchInputs("on", ["NS_NVRAM_NATIVE_WIRE=1"], args, (fd,),
                        record["device"], Path(record["bundle"]))


def witness(log_text: str, mode: str) -> dict:
    """Did THIS boot log run the requested arm? ok=False must not score PASS."""
    owner = OWNER.findall(log_text)
    if mode == "on":
        if REFUSAL.search(log_text):
            return {"mode": mode, "ok": False, "reason": "native NVRAM owner refused the launch"}
        if not owner:
            return {"mode": mode, "ok": False,
                    "reason": "no [NVRAM-NATIVE-WIRE] OWNER admitted line: native arm unproven"}
        return {"mode": mode, "ok": True, "owner_generation": int(owner[0])}
    if WIRE_TOKEN in log_text:
        return {"mode": mode, "ok": False, "reason": "wire-off run printed [NVRAM-NATIVE-WIRE]"}
    return {"mode": mode, "ok": True}


def store_witness(inputs: LaunchInputs) -> dict:
    """Read the stopped Store; ok needs a valid selected bank and a parseable partition map.

    `readable` separates "could not read" (UNMEASURED) from "read, and invalid" (FAIL).
    """
    if inputs.mode != "on" or inputs.bundle is None or inputs.device is None:
        return {"mode": inputs.mode, "ok": True, "readable": False}
    from sse2e import nvram_storage
    try:
        decoded = nvram_storage.inspect(inputs.bundle / "nvram-state/state.v1", inputs.device)
    except OSError as exc:  # absent/unopenable: this harness cannot score the device
        return {"mode": "on", "ok": False, "readable": False, "reason": f"Store unreadable: {exc}"}
    except ValueError as exc:  # opened, and the bytes are not a valid Store for this device
        return {"mode": "on", "ok": False, "readable": True, "reason": f"Store invalid: {exc}"}
    ok = decoded["selected_bank"] is not None and not decoded["partition_error"]
    out = {"mode": "on", "ok": ok, "readable": True,
           "selected_bank": decoded["selected_bank"],
           "host_generation": decoded["host_generation"],
           "selected_guest_generation": decoded["selected_guest_generation"],
           "partition_error": decoded["partition_error"], "sha256": decoded["sha256"]}
    if not ok:
        out["reason"] = "stopped Store has no valid selected bank"
    return out


def app_default_witness(profile: dict, log_text: str) -> dict:
    """An app-created eligible 9.2.2 Mac must boot with its native device (#2759 default).

    For lanes that create their Mac through the packaged app: the stored profile must
    carry an enabled `native_nvram_device`, and that boot's log must show the engine
    admitting it. Either missing means the product default silently stopped applying,
    which these lanes would otherwise never notice. Not established: anything about
    Restart, persistence or which startup reader wins.
    """
    device = profile.get("native_nvram_device")
    disabled = bool(profile.get("native_nvram_disabled"))
    record = {"device": device, "disabled": disabled, "witness": witness(log_text, "on")}
    if not device or disabled:
        record.update(ok=False, reason="app-created Mac has no enabled native NVRAM device "
                                       "(the eligible-Mac default is on)")
    elif not record["witness"]["ok"]:
        record.update(ok=False, reason=f"app launch: {record['witness']['reason']}")
    else:
        record["ok"] = True
    return record
