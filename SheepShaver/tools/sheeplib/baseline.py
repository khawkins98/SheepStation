"""Generate truth-grade evidence for a committed NewWorld baseline contract (#381).

The committed TOML names the support envelope. This module resolves the profile and the
user-supplied proprietary assets, validates that they still agree with that envelope, and
measures full SHA-256 identities into a portable JSON object. It deliberately does not
replace the E2E scenario key, whose sampled hashes keep repeated performance runs cheap.
"""

from __future__ import annotations

import hashlib
import json
import os
import platform
import subprocess
import tomllib
from dataclasses import asdict, dataclass
from datetime import datetime, timezone
from pathlib import Path
from typing import Callable, Mapping

from . import assets as assets_mod
from . import build_identity as build_identity_mod
from . import preflight as preflight_mod
from . import profiles as profiles_mod


TOOLS_DIR = Path(__file__).resolve().parent.parent
SHEEPSHAVER_DIR = TOOLS_DIR.parent
REPO_ROOT = SHEEPSHAVER_DIR.parent
DEFAULT_CONTRACT = TOOLS_DIR / "baselines" / "newworld-921.toml"
DEFAULT_BINARY = SHEEPSHAVER_DIR / "src" / "Unix" / "SheepShaver"
SUPPORTED_STATUSES = {"candidate", "compatibility-confirmation", "research-witness"}

# These ambient variables select inputs whose bytes are independently hashed below. Every
# other NS_* variable can alter the harness or emulator without appearing in the committed
# profile, so a release-qualified run must reject it rather than silently inherit it.
ALLOWED_AMBIENT_NS_BINDINGS = {
    "NS_SLOT_BINARY": "build.sha256",
    "NS_SHEEP_ROM_NEWWORLD": "assets.rom-newworld.sha256",
    "NS_M18_ASSET": "assets.trampoline-elf.sha256",
    "NS_SHEEP_TRAMPOLINE_ELF": "assets.trampoline-elf.sha256",
    "NS_SHEEP_ISO_921": "assets.iso-921.sha256",
    # #2527: the supported 9.2.2 path's own documented selectors. Each changes only WHICH file
    # resolves for an identity asset; the bytes are still sha256-checked against the contract
    # below, so a selector cannot change what the emulator boots unrecorded. Without these a
    # contributor who points NS_SHEEP_ISO_922 at their installer had `make e2e` refused.
    "NS_SHEEP_ISO_922": "assets.iso-922.sha256",
    "NS_SHEEP_ROM_NEWWORLD_922": "assets.rom-newworld-922.sha256",
    "NS_SHEEP_ROM_CACHE": "assets.rom-newworld-922.sha256",
    "NS_SHEEP_ASSETS_IGNORE_STAGED": "assets.*.sha256",
    # #219: host thread QoS setting for live guest boots; bounded to the exact modes
    # ns_thread_qos.h accepts so invalid values fail closed and unknown NS_* still reject.
    "NS_THREAD_QOS": "host.thread_qos",
}

ALLOWED_THREAD_QOS_VALUES = frozenset({"interactive", "observe", "off", "0"})

# Boot-admission bookkeeping that ns-boot-lock.sh exports to the command it admits (#2299).
# WHY (technical): the refusal above exists so nothing outside the profile can change what the
# emulator does unrecorded. NS_BOOT_ADMITTED changes nothing the guest sees: the emulator never
# reads it (no getenv in SheepShaver/src), the slot wrapper's BOOT-SIG hashes only its explicit
# launch env, and its only readers are admission checks (ns-boot-lock.sh, ss-slot-boot.sh's
# --exclusive refusal, run_newworld.py's exclusive wait, the Photoshop runner's token binding).
# WHY (plain): refusing it meant e2e-newworld could not be given a boot slot, so it could run
# inside another agent's timing measurement. It is accepted only with a value ns-boot-lock.sh
# writes, kept OUT of ambient_ns_bindings (so admitted and unadmitted evidence still compare
# equal) and recorded separately under "admission".
ADMISSION_MARKERS = {"NS_BOOT_ADMITTED": frozenset({"shared", "exclusive", "1"})}


class BaselineError(RuntimeError):
    """The contract or measured checkout cannot support a baseline claim."""


@dataclass(frozen=True)
class BaselineContract:
    schema_version: int
    id: str
    status: str
    profile: str
    guest_os: str
    host_os: str
    host_arch: str
    identity_assets: tuple[str, ...]
    optional_assets: tuple[str, ...]
    source_media_asset: str
    source_media_policy: str
    source_media_immutable: bool
    minimum_release_runs: int
    require_clean_worktree: bool
    blocked_by: tuple[int, ...]
    asset_sha256: dict[str, str]
    expected: dict[str, str]
    lifecycle_markers: tuple[str, ...]
    path: Path
    sha256: str


def sha256_file(path: Path, chunk_size: int = 1 << 20) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as source:
        while data := source.read(chunk_size):
            digest.update(data)
    return digest.hexdigest()


def _required_text(raw: dict, key: str, path: Path) -> str:
    value = raw.get(key)
    if not isinstance(value, str) or not value.strip():
        raise BaselineError(f"baseline contract {path} needs non-empty {key!r}")
    return value.strip()


def _string_list(raw: dict, key: str, path: Path, *, allow_empty: bool = False) -> tuple[str, ...]:
    value = raw.get(key)
    if not isinstance(value, list) or not all(isinstance(item, str) and item for item in value):
        raise BaselineError(f"baseline contract {path} needs a string array {key!r}")
    if not allow_empty and not value:
        raise BaselineError(f"baseline contract {path} needs at least one {key!r} entry")
    if len(value) != len(set(value)):
        raise BaselineError(f"baseline contract {path} has duplicate {key!r} entries")
    return tuple(value)


def load_contract(path: Path | None = None) -> BaselineContract:
    path = (path or DEFAULT_CONTRACT).resolve()
    if not path.is_file():
        raise BaselineError(f"baseline contract not found: {path}")
    try:
        with path.open("rb") as source:
            raw = tomllib.load(source)
    except tomllib.TOMLDecodeError as exc:
        raise BaselineError(f"baseline contract is not valid TOML ({path}): {exc}") from exc

    schema = raw.get("schema_version")
    if schema != 1:
        raise BaselineError(f"unsupported baseline schema {schema!r} in {path}; expected 1")
    expected = raw.get("expected")
    if not isinstance(expected, dict) or not expected:
        raise BaselineError(f"baseline contract {path} needs a non-empty [expected] table")
    if not all(isinstance(k, str) and isinstance(v, str) and v for k, v in expected.items()):
        raise BaselineError(f"baseline contract {path} [expected] values must be non-empty strings")
    lifecycle = raw.get("lifecycle")
    if not isinstance(lifecycle, dict):
        raise BaselineError(f"baseline contract {path} needs a [lifecycle] table")
    markers = _string_list(lifecycle, "markers", path)
    blockers = raw.get("blocked_by", [])
    if not isinstance(blockers, list) or not all(isinstance(value, int) and value > 0
                                                 for value in blockers):
        raise BaselineError(f"baseline contract {path} blocked_by must contain issue numbers")
    status = _required_text(raw, "status", path)
    if status not in SUPPORTED_STATUSES:
        raise BaselineError(
            f"baseline contract {path} has unsupported status {status!r}; expected one of "
            + ", ".join(sorted(SUPPORTED_STATUSES)))
    # Support-grade names are claims that the lifecycle reproduces now. Conversely, a
    # research witness must name the issue preventing promotion. Keeping those states
    # disjoint prevents a blocked experiment from being cited as confirmed merely because
    # its TOML retained an optimistic status (#1141).
    if status in {"candidate", "compatibility-confirmation"} and blockers:
        raise BaselineError(
            f"baseline contract {path} status {status!r} cannot carry blocked_by")
    if status == "research-witness" and not blockers:
        raise BaselineError(
            f"baseline contract {path} research-witness must name blocked_by")
    identity_assets = _string_list(raw, "identity_assets", path)
    pinned_hashes = raw.get("asset_sha256")
    if not isinstance(pinned_hashes, dict) or set(pinned_hashes) != set(identity_assets):
        raise BaselineError(
            f"baseline contract {path} [asset_sha256] must pin every identity asset exactly")
    if not all(isinstance(value, str) and len(value) == 64
               and all(ch in "0123456789abcdef" for ch in value)
               for value in pinned_hashes.values()):
        raise BaselineError(f"baseline contract {path} has an invalid SHA-256 identity")
    minimum_runs = raw.get("minimum_release_runs")
    if not isinstance(minimum_runs, int) or minimum_runs < 1:
        raise BaselineError(f"baseline contract {path} minimum_release_runs must be >= 1")
    require_clean = raw.get("require_clean_worktree")
    if require_clean is not True:
        raise BaselineError(f"baseline contract {path} must require a clean worktree")
    immutable = raw.get("source_media_immutable")
    if immutable is not True:
        raise BaselineError(f"baseline contract {path} must require immutable source media")
    policy = _required_text(raw, "source_media_policy", path)
    supported_policies = {"copy-per-run", "transient-locked-ata-wrapper"}
    if policy not in supported_policies:
        raise BaselineError(
            f"unsupported source media policy {policy!r}; expected one of "
            + ", ".join(sorted(supported_policies)))

    return BaselineContract(
        schema_version=1,
        id=_required_text(raw, "id", path),
        status=status,
        profile=_required_text(raw, "profile", path),
        guest_os=_required_text(raw, "guest_os", path),
        host_os=_required_text(raw, "host_os", path),
        host_arch=_required_text(raw, "host_arch", path),
        identity_assets=identity_assets,
        optional_assets=_string_list(raw, "optional_assets", path, allow_empty=True),
        source_media_asset=_required_text(raw, "source_media_asset", path),
        source_media_policy=policy,
        source_media_immutable=True,
        minimum_release_runs=minimum_runs,
        require_clean_worktree=True,
        blocked_by=tuple(blockers),
        asset_sha256=dict(sorted(pinned_hashes.items())),
        expected=dict(sorted(expected.items())),
        lifecycle_markers=markers,
        path=path,
        sha256=sha256_file(path),
    )


def _profile_payload(profile: profiles_mod.ResolvedProfile, prefs_sha256: str,
                     ambient_bindings: dict[str, str]) -> dict[str, object]:
    return {
        "name": profile.name,
        "chain": profile.chain,
        "label": profile.label,
        "timeout": profile.timeout,
        "prefs_sha256": prefs_sha256,
        "expect": profile.expect,
        "absent": profile.absent,
        "reached": profile.reached,
        "assets": profile.assets,
        "ata_image": profile.ata_image,
        "env": profile.env,
        "env_defaults": profile.env_defaults,
        "ambient_ns_bindings": ambient_bindings,
    }


def _contract_public(contract: BaselineContract) -> dict[str, object]:
    payload = asdict(contract)
    payload.pop("path")
    payload.pop("sha256")
    payload["lifecycle_markers"] = list(contract.lifecycle_markers)
    payload["identity_assets"] = list(contract.identity_assets)
    payload["optional_assets"] = list(contract.optional_assets)
    payload["blocked_by"] = list(contract.blocked_by)
    return payload


def validate_release_environment(
    environ: Mapping[str, str] | None = None,
) -> dict[str, str]:
    """Return path-free bindings for allowed ambient NS_* selectors; reject controls."""
    source = os.environ if environ is None else environ
    for name, allowed in ADMISSION_MARKERS.items():
        value = source.get(name)
        if value and value not in allowed:
            raise BaselineError(
                f"release baseline refuses {name}={value!r}: not a value ns-boot-lock.sh writes")
    present = sorted(name for name, value in source.items()
                     if name.startswith("NS_") and value and name not in ADMISSION_MARKERS)
    unexpected = [name for name in present if name not in ALLOWED_AMBIENT_NS_BINDINGS]
    if unexpected:
        raise BaselineError(
            "release baseline refuses ambient emulator/harness controls: "
            + ", ".join(unexpected))
    if "NS_THREAD_QOS" in present:
        qos_value = source["NS_THREAD_QOS"]
        if qos_value not in ALLOWED_THREAD_QOS_VALUES:
            raise BaselineError(
                f"release baseline refuses NS_THREAD_QOS={qos_value!r}: "
                "expected one of interactive, observe, off, 0")
    return {name: ALLOWED_AMBIENT_NS_BINDINGS[name] for name in present}


def release_admission(environ: Mapping[str, str] | None = None) -> dict[str, str]:
    """The boot admission this run inherited, for the record only (never compared)."""
    source = os.environ if environ is None else environ
    return {name: source.get(name) or "none" for name in ADMISSION_MARKERS}


def current_git_head(repo_root: Path | None = None) -> str:
    root = (repo_root or REPO_ROOT).resolve()
    proc = subprocess.run(["git", "rev-parse", "HEAD"], cwd=root,
                          capture_output=True, text=True)
    if proc.returncode != 0 or not proc.stdout.strip():
        raise BaselineError("could not resolve source commit for baseline evidence")
    return proc.stdout.strip()


def current_worktree_dirty(repo_root: Path | None = None) -> bool:
    root = (repo_root or REPO_ROOT).resolve()
    proc = subprocess.run(
        ["git", "status", "--porcelain", "--untracked-files=normal"], cwd=root,
        capture_output=True, text=True)
    if proc.returncode != 0:
        raise BaselineError("could not inspect source worktree for baseline evidence")
    return bool(proc.stdout.strip())


def validate_evidence(evidence: dict[str, object], contract: BaselineContract,
                      *, repo_root: Path | None = None,
                      binary_path: Path | None = None,
                      source_media_path: Path | None = None,
                      slot_boot: Path | None = None,
                      asset_manifest_path: Path | None = None,
                      user_config_path: Path | None = None,
                      repo_assets_dir: Path | None = None,
                      require_fresh_binary: bool = True,
                      ambient_env: Mapping[str, str] | None = None,
                      host_system: str | None = None,
                      host_machine: str | None = None,
                      git_head: str | None = None,
                      worktree_dirty: bool | None = None) -> None:
    """Re-measure stable launch identity and reject stale or internally-tampered evidence."""
    if evidence.get("schema_version") != 1:
        raise BaselineError("unsupported baseline evidence schema")
    if evidence.get("contract_sha256") != contract.sha256:
        raise BaselineError("baseline evidence does not match the committed contract")
    current = generate_evidence(
        contract,
        slot_boot=slot_boot,
        asset_manifest_path=asset_manifest_path,
        user_config_path=user_config_path,
        repo_assets_dir=repo_assets_dir,
        repo_root=repo_root,
        binary_path=binary_path,
        source_media_path=source_media_path,
        require_fresh_binary=require_fresh_binary,
        ambient_env=ambient_env,
        host_system=host_system,
        host_machine=host_machine,
        git_head=git_head,
        worktree_dirty=worktree_dirty,
    )
    for section in ("baseline", "source", "host", "build", "profile", "assets", "media"):
        if evidence.get(section) != current.get(section):
            raise BaselineError(
                f"baseline evidence {section} does not match the effective launch identity")


def generate_evidence(
    contract: BaselineContract,
    *,
    slot_boot: Path | None = None,
    asset_manifest_path: Path | None = None,
    user_config_path: Path | None = None,
    repo_assets_dir: Path | None = None,
    repo_root: Path | None = None,
    binary_path: Path | None = None,
    source_media_path: Path | None = None,
    require_fresh_binary: bool = True,
    ambient_env: Mapping[str, str] | None = None,
    host_system: str | None = None,
    host_machine: str | None = None,
    git_head: str | None = None,
    worktree_dirty: bool | None = None,
    now: Callable[[], datetime] | None = None,
) -> dict[str, object]:
    """Validate the contract and return portable, full-hash evidence."""
    ambient_bindings = validate_release_environment(ambient_env)
    profile = profiles_mod.resolve_profile(contract.profile, slot_boot=slot_boot)
    declared = set(profile.assets)
    if profile.ata_image:
        declared.add(profile.ata_image)
    named = set(contract.identity_assets) | set(contract.optional_assets)
    undeclared = sorted(named - declared)
    if undeclared:
        raise BaselineError(
            "baseline identity asset(s) are not declared by resolved profile "
            f"{contract.profile!r}: {', '.join(undeclared)}")
    if contract.source_media_asset not in declared:
        raise BaselineError(
            f"baseline source media {contract.source_media_asset!r} is not declared by "
            f"resolved profile {contract.profile!r}")
    if (contract.source_media_policy == "copy-per-run"
            and profile.ata_image != contract.source_media_asset):
        raise BaselineError(
            f"copy-per-run source {contract.source_media_asset!r} does not match profile "
            f"ATA_IMAGE {profile.ata_image!r}")

    actual_system = host_system or platform.system()
    actual_machine = host_machine or platform.machine()
    if actual_system != contract.host_os or actual_machine != contract.host_arch:
        raise BaselineError(
            f"baseline host is {contract.host_os}/{contract.host_arch}, got "
            f"{actual_system}/{actual_machine}")

    binary = (binary_path or DEFAULT_BINARY).resolve()
    environment = os.environ if ambient_env is None else ambient_env
    selected_binary = environment.get("NS_SLOT_BINARY")
    if (selected_binary and Path(selected_binary).expanduser().resolve() != binary):
        raise BaselineError(
            "measured binary does not match the ambient NS_SLOT_BINARY launch selector")
    binary_checks = preflight_mod.check_binary(binary, require_fresh=require_fresh_binary)
    blockers = [check for check in binary_checks if check.blocking]
    if blockers:
        raise BaselineError("baseline binary is not usable: "
                            + "; ".join(check.detail for check in blockers))

    prefs = Path(profile.prefs)
    if not prefs.is_absolute():
        prefs = (repo_root or REPO_ROOT) / prefs
    prefs = prefs.resolve()
    if not prefs.is_file():
        raise BaselineError(f"baseline prefs template not found: {prefs}")
    prefs_sha = sha256_file(prefs)
    profile_payload = _profile_payload(profile, prefs_sha, ambient_bindings)
    profile_encoded = json.dumps(profile_payload, sort_keys=True,
                                 separators=(",", ":")).encode()

    resolutions = assets_mod.resolve_all(
        sorted(named), deep=True, manifest_path=asset_manifest_path,
        user_config_path=user_config_path, repo_assets_dir=repo_assets_dir)
    measured: dict[str, dict[str, object]] = {}
    for name in contract.identity_assets:
        resolution = resolutions[name]
        measured_path = (source_media_path.resolve()
                         if name == contract.source_media_asset and source_media_path is not None
                         else resolution.path)
        if measured_path is None or not measured_path.is_file():
            reason = "; ".join(resolution.problems) if resolution.found else "not found"
            raise BaselineError(f"baseline asset {name!r} is not usable: {reason}")
        if source_media_path is None and not resolution.ok:
            raise BaselineError(
                f"baseline asset {name!r} is not usable: " + "; ".join(resolution.problems))
        measured_sha = sha256_file(measured_path)
        if measured_sha != contract.asset_sha256[name]:
            raise BaselineError(
                f"baseline asset {name!r} sha256 is {measured_sha}, expected "
                f"{contract.asset_sha256[name]}")
        measured[name] = {
            "present": True,
            "source": ("launch-media" if name == contract.source_media_asset
                       and source_media_path is not None else resolution.stable_source),
            "size": measured_path.stat().st_size,
            "sha256": measured_sha,
        }
    for name in contract.optional_assets:
        resolution = resolutions[name]
        if resolution.found and not resolution.ok:
            raise BaselineError(
                f"optional baseline asset {name!r} is present but wrong: "
                + "; ".join(resolution.problems))
        if resolution.ok and resolution.path is not None:
            measured[name] = {
                "present": True,
                "source": resolution.stable_source,
                "size": resolution.path.stat().st_size,
                "sha256": sha256_file(resolution.path),
            }
        else:
            measured[name] = {
                "present": False,
                "source": "derived-from-rom",
                "identity": "covered by rom-newworld",
            }

    root = (repo_root or REPO_ROOT).resolve()
    dirty = current_worktree_dirty(root) if worktree_dirty is None else worktree_dirty
    if contract.require_clean_worktree and dirty:
        raise BaselineError(
            "release baseline requires a clean source worktree; this run is non-qualifying")
    timestamp = (now or (lambda: datetime.now(timezone.utc)))().astimezone(timezone.utc)
    return {
        "schema_version": 1,
        "generated_at": timestamp.isoformat(),
        "baseline": _contract_public(contract),
        "contract_sha256": contract.sha256,
        # Recorded, not compared by verify_evidence (#2299): admission is not launch identity.
        "admission": release_admission(ambient_env),
        "source": {
            "git_head": git_head or current_git_head(root),
            "worktree_dirty": dirty,
            "source_reproducible": not dirty,
        },
        "host": {"system": actual_system, "machine": actual_machine},
        "build": {
            "binary": "SheepShaver",
            "size": binary.stat().st_size,
            "sha256": sha256_file(binary),
            # Added by #1957 beside, not instead of, the whole-file sha256: a hash of the
            # loaded Mach-O content that survives a rebuild in another checkout path.
            "build_identity": build_identity_mod.measure(binary),
            "freshness_checked": require_fresh_binary,
        },
        "profile": {
            **profile_payload,
            "configuration_sha256": hashlib.sha256(profile_encoded).hexdigest(),
        },
        "assets": measured,
        "media": {
            "source_asset": contract.source_media_asset,
            "policy": contract.source_media_policy,
            "source_immutable": contract.source_media_immutable,
        },
    }


def write_evidence(path: Path, evidence: dict[str, object]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(evidence, indent=2, sort_keys=True) + "\n")
