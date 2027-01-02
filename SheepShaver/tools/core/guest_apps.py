#!/usr/bin/env python3
"""Find and verify the guest programs that SheepStation-Apps builds for the Guest Tools disc.

  guest_apps.py path          print the verified bundle's directory
  guest_apps.py stage DIR     copy the verified programs and bundle into a launcher directory
  guest_apps.py install DIR   verify a freshly built bundle and cache it

guest-tools/sheepstation-apps-disc.lock.json pins one bundle by content_sha256 plus pinned disc
apps such as SheepBatchImage. NS_GUEST_APPS_BUNDLE names a bundle directory; otherwise the cache
under ~/Library/Caches/SheepStation/guest-apps is used. Nothing is downloaded, and a wrong bundle
is an error rather than a reason to look elsewhere.

The programs share one type and creator, so only hashes tell them apart. forks.json remains the
second check, reviewed here and independent of what the bundle says about itself.
"""
import argparse
import hashlib
import json
import os
import re
import shlex
import shutil
import stat
import sys
import tempfile
from pathlib import Path

SCRIPT = Path(__file__).resolve()
TOOLS = SCRIPT.parents[1]
LOCK = TOOLS / "guest-tools" / "sheepstation-apps-disc.lock.json"
SHARED_HEADERS = TOOLS / "guest-tools-launcher" / "shared-headers.json"
CACHE = Path.home() / "Library" / "Caches" / "SheepStation" / "guest-apps"
BUNDLE_ENV = "NS_GUEST_APPS_BUNDLE"
STAGED = "guest-apps"  # the verified bundle inside a launcher directory
MANIFEST = "bundle.json"
NOTICE = "NOTICE.txt"
LOCK_SCHEMA = "sheepstation-guest-apps-lock/1"
SCHEMA = "sheepstation-guest-apps/1"
UNPINNED = "0" * 64

# Artifact id: (program, icon stem). Moving another program to SheepStation-Apps is a row here,
# a new lock, and removal of its target from guest-tools-launcher/CMakeLists.txt.
APPS = {
    "desktop-setup": ("DesktopSetup", "desktop_setup"),
    "guest-system-report": ("GuestSystemReport", "guest_system_report"),
    "network-check": ("NetworkCheck", "network_check"),
    "open-start-page": ("OpenStartPage", "open_start_page"),
    "set-time-zone": ("SetTimeZone", "set_time_zone"),
    "shared-folder-helper": ("SharedFolderHelper", "shared_folder_helper"),
    "sheepstation-dock": ("SheepStationDock", "sheepstation_dock"),
    "system-preset": ("SystemPreset", "system_preset"),
}

REPOSITORY = r"https://github\.com/[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+"
COMMIT = r"[0-9a-f]{40}"
ARTIFACT_KEYS = {"file", "type", "creator", "data_sha256", "resource_sha256", "file_sha256"}
CONTENT_KEYS = ("schema", "version", "toolchain", "shared_headers", "artifacts", "files")


class GuestAppsError(ValueError):
    pass


def sha(data):
    return hashlib.sha256(data).hexdigest()


def require(condition, message):
    if not condition:
        raise GuestAppsError(message)


def unique_keys(pairs):
    value = dict(pairs)
    require(len(value) == len(pairs), "duplicate key")
    return value


def read_json(raw, label):
    try:
        value = json.loads(raw, object_pairs_hook=unique_keys)
    except (ValueError, RecursionError) as exc:
        raise GuestAppsError(f"{label} is not acceptable JSON: {exc}") from exc
    require(isinstance(value, dict), f"{label} is not an object")
    return value


DISC_APP_KEYS = {
    "package_id",
    "name",
    "install_path",
    "source_commit",
    "file_type",
    "creator",
    "pef_sha256",
    "resource_sha256",
}


def read_lock():
    lock = read_json(LOCK.read_bytes(), LOCK.name)
    base_keys = {"schema", "version", "content_sha256", "shared_headers", "repository", "commit"}
    require(set(lock) in (base_keys, base_keys | {"disc_apps"})
            and isinstance(lock["shared_headers"], dict)
            and set(lock["shared_headers"]) == {"version", "files"}
            and lock["schema"] == LOCK_SCHEMA and type(lock["version"]) is int
            and re.fullmatch(r"[0-9a-f]{64}", str(lock["content_sha256"]))
            and re.fullmatch(REPOSITORY, str(lock["repository"]))
            and re.fullmatch(COMMIT, str(lock["commit"])), f"{LOCK.name} is malformed")
    if "disc_apps" in lock:
        disc_apps = lock["disc_apps"]
        require(isinstance(disc_apps, dict), f"{LOCK.name} is malformed")
        for entry in disc_apps.values():
            require(
                isinstance(entry, dict)
                and set(entry) == DISC_APP_KEYS
                and all(isinstance(v, str) and v for v in entry.values())
                and re.fullmatch(COMMIT, entry["source_commit"])
                and len(entry["file_type"]) == 4
                and len(entry["creator"]) == 4
                and re.fullmatch(r"[0-9a-f]{64}", entry["pef_sha256"])
                and re.fullmatch(r"[0-9a-f]{64}", entry["resource_sha256"]),
                f"{LOCK.name} is malformed",
            )
    require(lock["content_sha256"] != UNPINNED,
            f"{LOCK.name} is a placeholder: no SheepStation-Apps bundle is pinned yet")
    return lock


def disc_app_pin(key, lock=None):
    data = read_lock() if lock is None else lock
    disc_apps = data.get("disc_apps") or {}
    require(key in disc_apps, f"{LOCK.name} does not declare disc_apps[{key!r}]")
    return disc_apps[key]


def local_headers():
    """This checkout's shared header record, in the form a bundle and the lock carry it."""
    headers = read_json(SHARED_HEADERS.read_bytes(), SHARED_HEADERS.name)
    return {key: headers[key] for key in ("version", "files")}


def content_sha256(manifest):
    """Provenance is excluded: a squash merge changes the commit, not the programs."""
    content = {key: manifest[key] for key in CONTENT_KEYS}
    return sha(json.dumps(content, sort_keys=True, separators=(",", ":")).encode())


def expected_files():
    return {NOTICE, *(f"icons/{icon}_icon.r" for _, icon in APPS.values())}


def check_manifest(raw, lock):
    """Return bundle.json when it is exactly the pinned one.

    Messages never print an unchecked string raw: it could carry terminal control characters.
    """
    manifest = read_json(raw, MANIFEST)
    require(set(manifest) == {*CONTENT_KEYS, "content_sha256", "provenance"},
            f"{MANIFEST} has unexpected keys")
    require(manifest["schema"] == SCHEMA, f"{MANIFEST} has an unsupported schema")
    require(type(manifest["version"]) is int and manifest["version"] == lock["version"],
            f"bundle version is {manifest['version']!r}, the lock wants {lock['version']}")
    require(manifest["shared_headers"] == lock["shared_headers"],
            f"bundle was built with shared headers that differ from {LOCK.name}")
    require(manifest["shared_headers"] == local_headers(),
            f"bundle was built with shared headers that differ from {SHARED_HEADERS.name}")
    provenance = manifest["provenance"]
    require(isinstance(provenance, dict) and set(provenance) == {"repository", "commit", "dirty"}
            and re.fullmatch(REPOSITORY, str(provenance["repository"]))
            and re.fullmatch(COMMIT, str(provenance["commit"]))
            and type(provenance["dirty"]) is bool, f"{MANIFEST} has malformed provenance")
    require(isinstance(manifest["toolchain"], str), f"{MANIFEST} has a malformed toolchain")
    artifacts, files = manifest["artifacts"], manifest["files"]
    require(isinstance(artifacts, dict) and isinstance(files, dict)
            and all(isinstance(entry, dict) and set(entry) == ARTIFACT_KEYS
                    and all(isinstance(value, str) for value in entry.values())
                    for entry in artifacts.values())
            and all(isinstance(digest, str) for digest in files.values()),
            f"{MANIFEST} has a malformed inventory")
    require(set(artifacts) == set(APPS),
            f"bundle programs are {sorted(artifacts)}, not {sorted(APPS)}")
    # File names must equal the ones known here, so none can point outside the bundle.
    require(set(files) == expected_files(),
            f"bundle files are {sorted(files)}, not {sorted(expected_files())}")
    for key, (program, _) in APPS.items():
        require(artifacts[key]["file"] == f"{program}.bin",
                f"{key} is in {artifacts[key]['file']!r}, not {program}.bin")
    actual = content_sha256(manifest)
    require(manifest["content_sha256"] == actual, f"{MANIFEST} does not match its content_sha256")
    require(actual == lock["content_sha256"],
            f"bundle content_sha256 is {actual}, the lock wants {lock['content_sha256']}")
    return manifest


def read_tree(root):
    """Read exactly the expected regular files. Nothing named by the bundle is opened."""
    expected = {MANIFEST, *expected_files(), *(f"{program}.bin" for program, _ in APPS.values())}
    found, finder = {}, []
    for path in sorted(root.rglob("*")):
        name, mode = path.relative_to(root).as_posix(), path.lstat().st_mode
        if stat.S_ISDIR(mode) and name == "icons":
            continue
        if path.name == ".DS_Store" and stat.S_ISREG(mode):
            finder.append(shlex.quote(str(path)))
            continue
        require(stat.S_ISREG(mode), f"{name!r} is not a regular file")
        found[name] = path
    require(not finder, "Finder added a .DS_Store file. Delete it, then try again:\n  rm "
            + " ".join(finder))
    require(set(found) == expected,
            f"missing {sorted(expected - set(found))}, unexpected {sorted(set(found) - expected)}")
    return {name: path.read_bytes() for name, path in found.items()}


def check_program(data, program, entry):
    require(sha(data) == entry["file_sha256"], f"{program}.bin does not match its hash")
    name = program.encode("ascii")
    require(len(data) >= 128 and data[1] == len(name) and data[2:2 + len(name)] == name,
            f"{program}.bin holds another program")
    require((entry["type"], entry["creator"]) == ("APPL", "NSGT") and data[65:73] == b"APPLNSGT",
            f"{program}.bin is not APPL/NSGT")
    size, resource_size = (int.from_bytes(data[at:at + 4], "big") for at in (83, 87))
    start = 128 + (size + 127) // 128 * 128
    require(start + resource_size <= len(data), f"{program}.bin is truncated")
    require(sha(data[128:128 + size]) == entry["data_sha256"]
            and sha(data[start:start + resource_size]) == entry["resource_sha256"],
            f"{program}.bin does not match its fork hashes")


def load(root):
    """Return (manifest, {name: bytes}) for the pinned bundle at root, or raise."""
    root = Path(root)
    lock = read_lock()
    try:
        require(not root.is_symlink(), "is a symbolic link")
        require(root.is_dir(), "no such directory")
        contents = read_tree(root)
        manifest = check_manifest(contents[MANIFEST], lock)
        for name, digest in manifest["files"].items():
            require(sha(contents[name]) == digest, f"{name} does not match its hash")
        for key, (program, _) in APPS.items():
            check_program(contents[f"{program}.bin"], program, manifest["artifacts"][key])
    except GuestAppsError as exc:
        raise GuestAppsError(f"guest apps bundle {root}: {exc}") from exc
    return manifest, contents


def cache_dir(lock):
    return CACHE / lock["content_sha256"]


def resolve():
    """Return (directory, manifest, contents) of the pinned bundle."""
    lock = read_lock()
    override = os.environ.get(BUNDLE_ENV)
    if override:
        # make -C changes directory, so a relative path would not mean what the caller typed.
        require(os.path.isabs(override), f"{BUNDLE_ENV} must be an absolute path, not {override!r}")
        root = Path(override)
        return (root, *load(root))
    root = cache_dir(lock)
    build = f"""Build and cache it:
  git clone {lock['repository']}
  cd SheepStation-Apps
  git checkout {lock['commit']}
  make toolchain
  make guest-tools
  python3 {shlex.quote(str(SCRIPT))} install out/guest-tools
Or set {BUNDLE_ENV} to the absolute path of the built out/guest-tools directory."""
    if not os.path.lexists(root):
        raise GuestAppsError(
            f"guest apps bundle version {lock['version']} is not cached at {root}\n{build}")
    try:
        return (root, *load(root))
    except GuestAppsError as exc:
        if ".DS_Store" in str(exc):
            raise
        raise GuestAppsError(f"{exc}\nDelete the damaged copy:\n  rm -rf {shlex.quote(str(root))}"
                             f"\n{build}") from exc


def write_tree(contents, target):
    """Replace target with these verified bytes, never leaving a partial bundle in its place."""
    target.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=target.parent, prefix=".guest-apps-") as tmp:
        new = Path(tmp) / "new"
        for name, data in contents.items():
            (new / name).parent.mkdir(parents=True, exist_ok=True)
            (new / name).write_bytes(data)
        if target.exists():
            target.rename(Path(tmp) / "old")
        new.rename(target)


def describe(manifest):
    """The hash is checked; nothing vouches for the commit a bundle says it came from."""
    source = manifest["provenance"]
    dirty = ", uncommitted changes" if source["dirty"] else ""
    return (f"guest apps bundle content_sha256 {manifest['content_sha256']} matches {LOCK.name}\n"
            f"claimed source, not authenticated: {source['repository']} {source['commit']}{dirty}")


def install(source):
    manifest, contents = load(source)
    target = cache_dir(read_lock())
    write_tree(contents, target)
    print(describe(manifest))
    return target


def stage(launcher_dir):
    """Put the programs beside the locally built ones, with the bundle that vouches for them."""
    _, manifest, contents = resolve()
    launcher_dir = Path(launcher_dir)
    write_tree(contents, launcher_dir / STAGED)
    for program, _ in APPS.values():
        shutil.copyfile(launcher_dir / STAGED / f"{program}.bin", launcher_dir / f"{program}.bin")
    print(describe(manifest))


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("path")
    for name in ("stage", "install"):
        commands.add_parser(name).add_argument("directory", type=Path)
    args = parser.parse_args()
    try:
        if args.command == "path":
            print(resolve()[0])
        elif args.command == "stage":
            stage(args.directory)
        else:
            print(install(args.directory))
    except (GuestAppsError, OSError) as exc:
        sys.exit(f"guest_apps: {exc}")


if __name__ == "__main__":
    main()
