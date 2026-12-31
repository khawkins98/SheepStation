#!/usr/bin/env python3
"""Build the SheepStation Guest Tools disc from its component manifest.

  make -C SheepShaver guest-tools-disc     # this host's complete disc (development)
  make-guest-tools-disc.py --release-bundle  # the release template + manifest the app ships

  make-guest-tools-disc.py --out IMG [--manifest JSON] [--artifact ID=PATH ...]
                           [--artifact-dir DIR | --launcher BIN | --without-launcher]
                           [--state-dir DIR | --ca DER | --without-ca]
  make-guest-tools-disc.py --template --bundle-dir DIR [--artifact ID=PATH ...]
                           [--artifact-dir DIR]
  (--release-bundle = --template --bundle-dir build/guest-tools/bundle, resolving
   manifest artifacts from build/guest-tools/launcher unless overridden)

Guest Tools is a general package of things installed into the guest (#3757). The manifest
(tools/guest-tools/guest-tools.json, schema sheepstation-guest-tools/1) lists its components.
Each component gets one folder on the disc, holding the files the manifest names; the disc's
top-level Read Me is generated from the manifest. A file's bytes come from exactly one of:

  source     a committed file beside the manifest (text files get classic Mac line endings)
  artifact   a build product passed with --artifact ID=PATH, MacBinary (e.g. the Retro68
             "Install Certificate" program, make guest-tools-launcher); never committed
  host       generated per host from a named generator (HOST_GENERATORS below), because the
             content differs on every computer (the SheepSSL CA). reserve_bytes is the most
             it may take

Adding a component is a manifest entry plus its files. A new *kind* of host-generated file is
the only change that needs code: a generator here and the same generator in SheepStation's
guest_tools.rs.

Two modes:

* Complete disc (default): host files are filled from this host now. Used for development and
  the guest runs recorded in docs/dev/SHEEPSSL-BRIDGE-SPIKE.md.
* Template (--template): host files are written as zero-filled placeholders of reserve_bytes
  each. The release ships this template; SheepStation copies it into Application Support and
  writes each host file into its own preallocated extent (guest_tools.rs), so users need
  neither hfsutils nor Docker, and nothing is ever mounted. --bundle-dir also writes the
  manifest copy and guest-tools-bundle.json (hashes and versions) that the app reads.

hfsutils only (hformat, hmkdir, hcopy, hattrib, hls) writes the image as a file. Nothing is
mounted by the kernel. hfsutils keeps its "current volume" in $HOME/.hcwd, so every call here
runs with a private HOME and cannot disturb another hfsutils user on the host. The finished
volume is wrapped in a driver-free Apple Partition Map (apm.wrap_hfs_data_only), the
software-disc shape the Software Library stages: Mac OS 9's CD driver does not mount a bare
HFS volume (VERIFIED, r3 in the design note: the Finder offered to initialize it).

Why the certificate component cannot install the CA by itself: docs/dev/SHEEPSSL-BRIDGE-SPIKE.md,
"Guest Tools CA install". The browsers' own dialog is the only path that cannot corrupt a
profile.
"""
import argparse
import hashlib
import json
import os
import pwd
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

_TOOLS = Path(__file__).resolve().parents[1]
for _sub in (_TOOLS, _TOOLS / "core"):
    if str(_sub) not in sys.path:
        sys.path.insert(0, str(_sub))
import apm  # noqa: E402
import guest_apps  # noqa: E402
from sheeplib import hfs  # noqa: E402

HERE = Path(__file__).resolve().parents[1]
DEFAULT_MANIFEST = HERE / "guest-tools" / "guest-tools.json"
SCHEMA = "sheepstation-guest-tools/1"
BUNDLE_SCHEMA = "sheepstation-guest-tools-bundle/1"
TEMPLATE_NAME = "sheepstation-guest-tools-template.img"
BUNDLE_RECORD = "guest-tools-bundle.json"
# The Install Certificate program's runtime notice, shipped by package-release.py beside the
# other notices. It is the only program on the disc today; a second one adds its notice here.
LAUNCHER_NOTICE = HERE / "guest-tools-launcher" / "NOTICE.txt"
BUNDLE_NOTICE = "launcher-NOTICE.txt"
# Programs from SheepStation-Apps carry their own notice. The bundle record that pins it travels
# with it, so package-release.py can check the notice it ships against the lock.
APPS_NOTICE = "guest-apps-NOTICE.txt"
APPS_RECORD = "guest-apps-bundle.json"
DEFAULT_BUNDLE_DIR = HERE.parent / "build" / "guest-tools" / "bundle"
DEFAULT_LAUNCHER_DIR = HERE.parent / "build" / "guest-tools" / "launcher"
DEFAULT_LAUNCHER = DEFAULT_LAUNCHER_DIR / "InstallCertificate.bin"
TOP_READ_ME = "Read Me"
WIZARD_INDEX = "Guest Tools Index"
RESERVED_ROOT_NAMES = (TOP_READ_ME, WIZARD_INDEX)
# The HFS volume plus headroom; 4 MiB keeps room for future small components. The image is a
# whole number of 2,048-byte CD sectors, which `sheep preflight --optical` requires.
IMAGE_BYTES = 4 * 1024 * 1024
MAX_NAME = 31          # HFS file and folder names
MAX_VOLUME_NAME = 27   # HFS volume names
MAX_RESERVE = 64 * 1024
HOST_GENERATORS = ("sheepssl-ca-der", "sheepssl-ca-fingerprints", "host-timezone")
APPLICABILITY_CHECKS = ("sheepssl-on", "printer-on", "hosted-opengl-display")
LINE_ENDINGS = {"cr": "\r", "crlf": "\r\n"}
WIZARD_MODES = ("run", "interactive")
WIZARD_FIELDS = ("wizard_order", "wizard_default", "wizard_entry", "wizard_mode")
WIZARD_SUMMARY_MAX = 120
WIZARD_MAX_ITEMS = 16  # kMaxWizardItems in setup_guest_tools.c
# Kept for the Makefile's --launcher flag: the certificate component's program.
LAUNCHER_ARTIFACT = "install-certificate"
ARTIFACT_FILENAMES = {
    "install-certificate": "InstallCertificate.bin",
    "set-time-zone": "SetTimeZone.bin",
    "network-check": "NetworkCheck.bin",
    "shared-folder-helper": "SharedFolderHelper.bin",
    "desktop-setup": "DesktopSetup.bin",
    "get-classic-software": "GetClassicSoftware.bin",
    "guest-system-report": "GuestSystemReport.bin",
    "system-preset": "SystemPreset.bin",
    "setup-guest-tools": "SetupGuestTools.bin",
    "open-start-page": "OpenStartPage.bin",
    "setup-printer": "SetupPrinter.bin",
    "sheepstation-settings": "SheepStationSettings.bin",
    "setup-hibernate": "SetupHibernate.bin",
    "hibernate-extension": "HibernateExtension.bin",
    "setup-webcam": "SetupWebcam.bin",
    "webcam-extension": "WebcamExtension.bin",
    "setup-pointer": "SetupPointer.bin",
    "pointer-extension": "PointerExtension.bin",
    "sheepstation-dock": "SheepStationDock.bin",
    "sheepstation-agent": "SheepStationAgent.bin",
    "setup-agent": "SetupAgent.bin",
    "install-hosted-opengl": "OpenGLSetupInstall.bin",
    "restore-apple-opengl": "OpenGLSetupRestore.bin",
}

FORK_LOCK = LAUNCHER_NOTICE.with_name("forks.json")


# Retro68 stamps both dates at build time. The wizard compares whole-file
# digests, so an unchanged rebuild used to offer "v12 -> v12". Use the
# original v1.0.0-rc.2 MacBinary dates (seconds since 1904) as fixed build
# epochs so existing receipts stay valid. These are never payload hashes.
# New tools use the earliest epoch. Keep these constants across pin refreshes.
RC2_BUILD_EPOCHS = {
    "desktop-setup": 3880448122,
    "get-classic-software": 3880448118,
    "guest-system-report": 3880448111,
    "hibernate-extension": 3880448152,
    "install-certificate": 3880448104,
    "network-check": 3880448107,
    "open-start-page": 3880448115,
    "pointer-extension": 3880448155,
    "set-time-zone": 3880448106,
    "setup-guest-tools": 3880448114,
    "setup-hibernate": 3880448131,
    "setup-pointer": 3880448144,
    "setup-printer": 3880448123,
    "setup-webcam": 3880448137,
    "shared-folder-helper": 3880448109,
    "sheepstation-dock": 3880448150,
    "sheepstation-settings": 3880448125,
    "system-preset": 3880448120,
    "webcam-extension": 3880448154,
}


def release_macbinary(key, data):
    """Normalize only dates and their dependent CRC on a private staging copy."""
    if len(data) < 128 or _macbinary_crc16(data[:124]) != int.from_bytes(data[124:126], "big"):
        sys.exit(f"invalid Guest Tools MacBinary header CRC for {key}")
    header = bytearray(data[:128])
    epoch = RC2_BUILD_EPOCHS.get(key, min(RC2_BUILD_EPOCHS.values()))
    header[91:99] = epoch.to_bytes(4, "big") * 2
    header[124:126] = _macbinary_crc16(header[:124]).to_bytes(2, "big")
    return bytes(header) + data[128:]


def macbinary_forks(data):
    """Retro68 writes two 128-byte-aligned forks with no secondary header."""
    if len(data) < 128 or any(data[120:122]):
        sys.exit("invalid or unsupported Guest Tools MacBinary header")
    size = int.from_bytes(data[83:87], "big")
    resource_size = int.from_bytes(data[87:91], "big")
    start = 128 + (size + 127) // 128 * 128
    if start + resource_size > len(data):
        sys.exit("truncated Guest Tools MacBinary forks")
    return data[128:128 + size], data[start:start + resource_size]


def fork_hashes(data, resource):
    # MacBinary dates and their header CRC vary across clean Retro68 builds.
    # Both payloads, including an INIT's empty data fork, must match exactly.
    return {"data": sha256_hex(data), "resource": sha256_hex(resource)}


def release_forks():
    pins = json.loads(FORK_LOCK.read_text())
    if not isinstance(pins, dict) or set(pins) != known_artifacts(load_manifest(DEFAULT_MANIFEST)):
        raise ValueError("Guest Tools fork lock does not cover the current manifest")
    return pins


def check_release_inputs(inputs):
    try:
        pins = release_forks()
    except (OSError, ValueError) as exc:
        sys.exit(f"cannot read Guest Tools fork lock: {exc}")
    for key, data in inputs.items():
        if fork_hashes(*macbinary_forks(data)) != pins.get(key):
            sys.exit(f"Guest Tools fork mismatch for {key}. Rebuild guest-tools-launcher "
                     "and review forks.json for intentional changes.")


def check_guest_apps(inputs, artifact_dir, overridden=()):
    """The SheepStation-Apps programs must be the locked bundle's bytes.

    overridden names programs given with --artifact, which only a development disc may replace.
    A cached launcher directory carries its own bundle, which may be older than the lock.
    """
    try:
        if artifact_dir is None:
            _, _, contents = guest_apps.resolve()
        else:
            _, contents = guest_apps.load(artifact_dir / guest_apps.STAGED)
    except (guest_apps.GuestAppsError, OSError) as exc:
        sys.exit(f"{exc}\nRebuild with make -C SheepShaver guest-tools-launcher.")
    for key, (program, _) in guest_apps.APPS.items():
        if key not in overridden and inputs[key] != contents[f"{program}.bin"]:
            sys.exit(f"Guest Tools artifact {key} is not the program pinned by "
                     f"{guest_apps.LOCK.name}")
    return contents


# Compiled into SheepStation Agent only with NS_GUEST_AGENT_TEST_VERB (sheepstation_agent.c).
TEST_BUILD_MARKER = b"NS-TEST-BUILD-NOT-FOR-GUEST-TOOLS-DISC"


def refuse_test_builds(inputs):
    """No disc, and no reviewed fork list, may hold a program made only for tests."""
    for key, data in inputs.items():
        if TEST_BUILD_MARKER in data:
            sys.exit(f"Guest Tools artifact {key} is a test build (NS_GUEST_AGENT_TEST_VERB). "
                     "Rebuild it with make -C SheepShaver guest-tools-launcher.")


def candidate_forks():
    """Print candidates only from a maintainer's default build, never from overrides."""
    pins = {}
    for key in sorted(known_artifacts(load_manifest(DEFAULT_MANIFEST))):
        path = DEFAULT_LAUNCHER_DIR / ARTIFACT_FILENAMES[key]
        if not path.is_file():
            sys.exit(f"missing {path}. Run make -C SheepShaver guest-tools-launcher first.")
        data = path.read_bytes()
        if len(data) < 128 or data[2:2 + data[1]] != path.stem.encode("ascii"):
            sys.exit(f"unexpected MacBinary name in {path}")
        refuse_test_builds({key: data})
        pins[key] = fork_hashes(*macbinary_forks(data))
    return json.dumps(pins, sort_keys=True, indent=2)


# Clean-room Guest Tools digest computation (WC-3a).
# Behavioral/contract inspiration (Tier 2, zero code copied): Ptolemy v1.0-gold
# (dadanobel/ptolemy, commit 0f2112f4686204bd01d5a381d0adaee706b013ab,
# GPL-2.0-or-later), product/InstallCore.swift (classicVersion, installClassicATI,
# toolsDigest, L814-836, 1367-1387).
# Implemented independently for SheepStation's manifest, bundle record, and Guest Tools Index.
def compute_tools_digest(m, artifact_hashes=None):
    """Deterministic SHA-256 over schema, disc_version, components, and artifact hashes.

    Byte-for-byte identical to guest_tools.rs compute_tools_digest().
    """
    payload = {
        "artifacts": {k: str(v) for k, v in sorted((artifact_hashes or {}).items())},
        "components": {c["id"]: c["version"] for c in sorted(m["components"], key=lambda c: c["id"])},
        "disc_version": m["disc_version"],
        "schema": m["schema"],
    }
    raw = json.dumps(payload, separators=(",", ":"), sort_keys=True).encode("utf-8")
    return sha256_hex(raw)


class ManifestError(ValueError):
    pass


def _check_name(label, name, limit=MAX_NAME):
    if not isinstance(name, str) or not name:
        raise ManifestError(f"{label}: name must be a non-empty string")
    if ":" in name or any(ord(c) < 0x20 or ord(c) > 0x7E for c in name):
        raise ManifestError(f"{label}: {name!r} must be printable ASCII without ':'")
    if len(name) > limit:
        raise ManifestError(f"{label}: {name!r} is longer than HFS's {limit} characters")


def _check_code(label, code):
    if not isinstance(code, str) or len(code.encode("mac_roman", "strict")) != 4:
        raise ManifestError(f"{label}: type/creator {code!r} must be exactly 4 characters")


def _check_wizard_field(label, value):
    if any(ch in value for ch in ("|", "\r", "\n")):
        raise ManifestError(f"{label}: {value!r} must not contain '|', '\\r' or '\\n'")


def known_artifacts(m):
    """All artifact IDs referenced by components and the optional top-level wizard."""
    known = {f["artifact"] for c in m["components"] for f in c["files"] if "artifact" in f}
    if m.get("wizard") is not None:
        known.add(m["wizard"]["artifact"])
    return known


def validate_manifest(m):
    """Validate the manifest; the same rules as guest_tools.rs (Manifest::validate)."""
    if not isinstance(m, dict) or m.get("schema") != SCHEMA:
        raise ManifestError(f"schema must be {SCHEMA!r}")
    disc_version = m.get("disc_version")
    if not isinstance(disc_version, int) or isinstance(disc_version, bool) or disc_version < 1:
        raise ManifestError("disc_version must be an integer >= 1")
    _check_name("volume_name", m.get("volume_name"), MAX_VOLUME_NAME)
    ids, folders = set(), {name.lower() for name in RESERVED_ROOT_NAMES}
    wizard = m.get("wizard")
    if wizard is not None:
        if not isinstance(wizard, dict):
            raise ManifestError("wizard must be an object")
        _check_name("wizard: name", wizard.get("name"))
        if wizard["name"].lower() in folders:
            raise ManifestError(f"wizard: name {wizard['name']!r} is already used")
        folders.add(wizard["name"].lower())
        art = wizard.get("artifact")
        if not isinstance(art, str) or not art.strip():
            raise ManifestError("wizard: artifact is required")
        _check_code("wizard", wizard.get("type"))
        _check_code("wizard", wizard.get("creator"))
    comps = m.get("components")
    if not isinstance(comps, list) or not comps:
        raise ManifestError("components must be a non-empty list")
    wizard_count = 0
    for c in comps:
        cid = c.get("id")
        if not isinstance(cid, str) or not cid or not all(ch.islower() or ch.isdigit() or ch == "-"
                                                          for ch in cid):
            raise ManifestError(f"component id {cid!r} must be lowercase letters, digits and '-'")
        if cid in ids:
            raise ManifestError(f"duplicate component id {cid!r}")
        ids.add(cid)
        for key in ("name", "description"):
            if not isinstance(c.get(key), str) or not c[key].strip():
                raise ManifestError(f"{cid}: {key} is required")
        if "wizard_summary" in c:
            # Disc 10 moves the summary into a wrapping detail pane. Older
            # wizards append it to the checkbox label on a compact desktop.
            limit = _summary_limit(disc_version)
            summary = c["wizard_summary"]
            if (not isinstance(summary, str) or not summary or "wizard_order" not in c
                    or summary != _sanitize_summary(summary, limit=limit)):
                raise ManifestError(f"{cid}: expected a short printable wizard_summary")
        ver = c.get("version")
        if not isinstance(ver, int) or isinstance(ver, bool) or ver < 1:
            raise ManifestError(f"{cid}: version must be an integer >= 1")
        _check_name(f"{cid}: folder", c.get("folder"))
        if c["folder"].lower() in folders:  # HFS compares names case-insensitively
            raise ManifestError(f"{cid}: folder {c['folder']!r} is already used")
        folders.add(c["folder"].lower())
        for key in ("instructions", "guide_url"):
            if key in c and (not isinstance(c[key], str) or not c[key].strip()):
                raise ManifestError(f"{cid}: {key} must be a non-empty string when given")
        check = c.get("applies_when")
        if check is not None and check not in APPLICABILITY_CHECKS:
            raise ManifestError(f"{cid}: unknown applies_when {check!r}")
        if check is not None and not c.get("not_applicable_note"):
            raise ManifestError(f"{cid}: applies_when needs a not_applicable_note")
        files = c.get("files")
        if not isinstance(files, list) or not files:
            raise ManifestError(f"{cid}: files must be a non-empty list")
        names = set()
        for f in files:
            _check_name(f"{cid}: file", f.get("name"))
            if f["name"].lower() in names:
                raise ManifestError(f"{cid}: duplicate file {f['name']!r}")
            names.add(f["name"].lower())
            _check_code(f"{cid}/{f['name']}", f.get("type"))
            _check_code(f"{cid}/{f['name']}", f.get("creator"))
            if f.get("type") == "shlb" or f["name"].lower() == "opengllibrary":
                raise ManifestError(
                    f"{cid}/{f['name']}: Guest Tools must never bundle shlb or OpenGLLibrary files"
                )
            kinds = [k for k in ("source", "artifact", "host") if k in f]
            if len(kinds) != 1:
                raise ManifestError(f"{cid}/{f['name']}: exactly one of source, artifact, host")
            if "source" in f:
                src = Path(f["source"])
                if src.is_absolute() or ".." in src.parts:
                    raise ManifestError(f"{cid}/{f['name']}: source must stay beside the manifest")
                if f.get("line_endings", "cr") not in LINE_ENDINGS and f.get("line_endings") != "binary":
                    raise ManifestError(f"{cid}/{f['name']}: line_endings is cr, crlf or binary")
            if "host" in f:
                if f["host"] not in HOST_GENERATORS:
                    raise ManifestError(f"{cid}/{f['name']}: unknown host generator {f['host']!r}")
                r = f.get("reserve_bytes")
                if not isinstance(r, int) or isinstance(r, bool) or not 0 < r <= MAX_RESERVE:
                    raise ManifestError(f"{cid}/{f['name']}: reserve_bytes must be 1..{MAX_RESERVE}")
        present_wizard = [k for k in WIZARD_FIELDS if c.get(k) is not None]
        if present_wizard:
            wizard_count += 1
            if wizard_count > WIZARD_MAX_ITEMS:
                raise ManifestError(f"Guest Tools supports at most {WIZARD_MAX_ITEMS} wizard entries")
            if len(present_wizard) != len(WIZARD_FIELDS):
                missing_w = [k for k in WIZARD_FIELDS if k not in present_wizard]
                raise ManifestError(
                    f"{cid}: wizard metadata requires all 4 fields; missing {', '.join(missing_w)}"
                )
            order = c["wizard_order"]
            if not isinstance(order, int) or isinstance(order, bool) or order < 1:
                raise ManifestError(f"{cid}: wizard_order must be an integer >= 1")
            if not isinstance(c["wizard_default"], bool):
                raise ManifestError(f"{cid}: wizard_default must be a boolean")
            entry = c["wizard_entry"]
            if not isinstance(entry, str) or not any(f["name"] == entry for f in files):
                raise ManifestError(f"{cid}: wizard_entry {entry!r} must match a file name")
            if c["wizard_mode"] not in WIZARD_MODES:
                raise ManifestError(f"{cid}: wizard_mode must be 'run' or 'interactive'")
            _check_wizard_field(f"{cid}: name", c["name"])
            _check_wizard_field(f"{cid}: folder", c["folder"])
            _check_wizard_field(f"{cid}: wizard_entry", entry)
    return m


def load_manifest(path):
    try:
        return validate_manifest(json.loads(Path(path).read_text()))
    except (OSError, json.JSONDecodeError) as exc:
        raise ManifestError(f"cannot read {path}: {exc}") from exc


def default_state_dir():
    """The bridge's state directory, chosen by its own rule (sheepssl_policy.cpp state_dir_for):
    NS_SHEEPSSL_DIR, else the account's home from the password database (not $HOME)."""
    env = os.environ.get("NS_SHEEPSSL_DIR")
    if env:
        return Path(env)
    home = pwd.getpwuid(os.getuid()).pw_dir
    return Path(home) / "Library/Application Support/SheepStation/sheepssl"


def _der_element(buf, off):
    """(start, total length) of the DER element at off; definite lengths only."""
    first = buf[off + 1]
    if first < 0x80:
        return off, 2 + first
    n = first & 0x7F
    return off, 2 + n + int.from_bytes(buf[off + 2:off + 2 + n], "big")


def fingerprints(der):
    """(IE5 fingerprint, Navigator fingerprint) exactly as each browser displays them.

    Measured on 9.2.2 (design note, r5): IE5's "Fingerprint" is the SHA-1 of the
    TBSCertificate (the signed part), not of the whole certificate; Navigator's "Certificate
    Fingerprint" (More Info) is the MD5 of the whole DER certificate.
    """
    def colon(h):
        return ":".join(h[i:i + 2] for i in range(0, len(h), 2)).upper()
    inner = 4 if der[1] == 0x82 else (3 if der[1] == 0x81 else 2)
    start, length = _der_element(der, inner)
    tbs = der[start:start + length]
    return colon(hashlib.sha1(tbs).hexdigest()), colon(hashlib.md5(der).hexdigest())


def fingerprints_text(der):
    """The "Fingerprints" file. Byte-for-byte the same as guest_tools.rs fingerprints_text."""
    if not der:
        return ("SheepStation certificate fingerprints\r\r"
                "This disc was made before this computer had a SheepStation certificate. In "
                "SheepStation, turn on SheepSSL for this Mac, start it, and insert Guest Tools "
                "again.\r").encode("ascii")
    sha1, md5 = fingerprints(der)
    return ("SheepStation certificate fingerprints\r\r"
            "Compare these with what the browser shows.\r\r"
            "Internet Explorer (Fingerprint):\r  " + sha1 + "\r\r"
            "Netscape (More Info, Certificate Fingerprint):\r  " + md5 + "\r").encode("ascii")


def top_read_me(m):
    """The disc's top-level Read Me, generated from the manifest so a new component needs no
    text edit here."""
    parts = [m["volume_name"] + "\r\r"]
    wizard = m.get("wizard")
    if wizard is not None:
        parts.append(
            f"This disc adds tools to this Mac. Double-click \"{wizard['name']}\" to choose "
            "which tools to set up, or open any folder and read its Read Me to run a tool on "
            "its own. Nothing on this disc changes the Mac until you run it.\r\r"
        )
    else:
        parts.append(
            "This disc adds tools to this Mac. Each folder holds one tool. Open the folder and "
            "read its Read Me first; nothing on this disc changes the Mac until you run it.\r\r"
        )
    for c in m["components"]:
        parts.append(f"{c['folder']} (version {c['version']})\r{c['description']}\r\r")
    parts.append(f"Guest Tools disc version {m['disc_version']}. SheepStation makes this disc; "
                 "to get the newest one, eject it and choose Insert Guest Tools again.\r")
    return "".join(parts).encode("ascii")


def _summary_limit(disc_version):
    return WIZARD_SUMMARY_MAX if disc_version >= 10 else 48


def _sanitize_summary(text, limit=WIZARD_SUMMARY_MAX):
    cleaned = "".join(
        " " if ch in ("|", "\r", "\n") or ord(ch) < 0x20 or ord(ch) > 0x7E else ch
        for ch in text
    )
    collapsed = " ".join(cleaned.split())
    if len(collapsed) <= limit:
        return collapsed
    cutoff = collapsed[:limit - 3]
    space = cutoff.rfind(" ")
    if space > limit // 2:
        cutoff = cutoff[:space]
    return cutoff.rstrip() + "..."


def wizard_index(m, tools_digest=None):
    """Generated root-level 'Guest Tools Index' for the setup wizard, sorted by (wizard_order, id)."""
    wizard_comps = [c for c in m["components"] if c.get("wizard_entry") is not None]
    wizard_comps.sort(key=lambda c: (c["wizard_order"], c["id"]))
    digest = tools_digest if tools_digest is not None else compute_tools_digest(m)
    lines = [
        "SHEEPSTATION-WIZARD/1",
        f"DISC_VERSION={m['disc_version']}",
        f"TOOLS_DIGEST={digest}",
    ]
    for c in wizard_comps:
        applies = c.get("applies_when") or "-"
        for label, val in (
            ("id", c["id"]),
            ("name", c["name"]),
            ("folder", c["folder"]),
            ("wizard_entry", c["wizard_entry"]),
            ("applies_when", applies),
        ):
            _check_wizard_field(f"{c['id']}: {label}", val)
        name_ascii = "".join(ch for ch in c["name"] if 0x20 <= ord(ch) <= 0x7E).strip()
        summary = c.get("wizard_summary") or _sanitize_summary(
            c["description"], _summary_limit(m["disc_version"]))
        lines.append(
            f"ITEM|{c['wizard_order']}|{1 if c['wizard_default'] else 0}|{c['wizard_mode']}|"
            f"{c['id']}|{name_ascii}|{c['folder']}|{c['wizard_entry']}|{applies}|{summary}"
        )
    return ("\r".join(lines) + "\r").encode("ascii")


def sanitize_tz_name(raw):
    cleaned = "".join(ch for ch in (raw or "") if 0x20 <= ord(ch) <= 0x7E).strip()
    return cleaned or "UTC"


def host_timezone():
    lt = time.localtime()
    # TZ overrides the system zone, so its offset may not belong to that zone's city.
    coordinates = None if "TZ" in os.environ else localtime_coordinates(Path("/etc/localtime"))
    return (int(lt.tm_gmtoff), lt.tm_isdst > 0, lt.tm_zone or "UTC", coordinates)


def zone_coordinates(zone, zone_tab, tzdata_zi):
    """(latitude, longitude) of an IANA zone's reference city in arc seconds, or None.

    tzdata_zi names the zone an alias stands for. Mirrors guest_tools.rs zone_coordinates.
    """
    positions = {}
    for line in zone_tab.split("\n"):
        fields = line.split("\t")
        if not line.startswith("#") and len(fields) >= 3:
            positions.setdefault(fields[2], fields[1])
    if zone not in positions:
        links = (line.split(" ") for line in tzdata_zi.split("\n"))
        zone = next((link[1] for link in links
                     if len(link) == 3 and link[0] == "L" and link[2] == zone), None)
    position = positions.get(zone, "")
    match = (re.fullmatch(r"([+-])([0-9]{2})([0-9]{2})()([+-])([0-9]{3})([0-9]{2})()", position)
             or re.fullmatch(r"([+-])([0-9]{2})([0-9]{2})([0-9]{2})"
                             r"([+-])([0-9]{3})([0-9]{2})([0-9]{2})", position))
    if not match:
        return None
    result = []
    for (sign, *angle), limit in ((match.groups()[:4], 90), (match.groups()[4:], 180)):
        degrees, minutes, seconds = (int(part or 0) for part in angle)
        total = degrees * 3600 + minutes * 60 + seconds
        if minutes > 59 or seconds > 59 or total > limit * 3600:
            return None
        result.append(-total if sign == "-" else total)
    return tuple(result)


def localtime_coordinates(localtime):
    """Coordinates for the zone localtime links to, from the tables beside that zone file."""
    try:
        root, found, zone = str(localtime.parent / os.readlink(localtime)).rpartition("/zoneinfo/")
        if not found:
            return None
        zoneinfo = Path(root) / "zoneinfo"
        zone_tab = (zoneinfo / "zone.tab").read_text(encoding="utf-8", errors="replace")
    except OSError:
        return None
    try:
        tzdata_zi = (zoneinfo / "tzdata.zi").read_text(encoding="utf-8", errors="replace")
    except OSError:
        tzdata_zi = ""
    return zone_coordinates(zone, zone_tab, tzdata_zi)


def timezone_text(gmt_offset_seconds, dst, tz_name, coordinates=None):
    """The host timezone file, byte-for-byte the same as guest_tools.rs timezone_text."""
    tz = sanitize_tz_name(tz_name)
    located = "" if coordinates is None else (
        f"LATITUDE_SECONDS={coordinates[0]}\rLONGITUDE_SECONDS={coordinates[1]}\r")
    return (
        f"SHEEPSTATION-TIMEZONE/1\r"
        f"GMT_OFFSET_SECONDS={int(gmt_offset_seconds)}\r"
        f"DST={1 if dst else 0}\r"
        f"TZ_NAME={tz}\r{located}"
    ).encode("ascii")


def ca_bytes(state_dir=None, ca=None):
    """This host's CA, DER. Only the certificate file is read; never the key beside it."""
    path = ca or ((state_dir or default_state_dir()) / "sheepssl-ca.der")
    if not path.is_file():
        return None, path
    der = path.read_bytes()
    if not der.startswith(b"\x30\x82"):
        sys.exit(f"{path} is not a DER certificate")
    return der, path


def host_content(generator, der, timezone=None):
    if generator == "sheepssl-ca-der":
        return der or b""
    if generator == "sheepssl-ca-fingerprints":
        return fingerprints_text(der)
    if generator == "host-timezone":
        if timezone is None:
            timezone = host_timezone()
        return timezone_text(*timezone)
    raise ManifestError(f"unknown host generator {generator!r}")


def check_macbinary(data, ftype, creator, label):
    # MacBinary: version 0 at byte 0, filename length 1..63, type/creator at 65..72.
    if len(data) < 128 or data[0] != 0 or not 1 <= data[1] <= 63 \
            or data[65:73] != (ftype + creator).encode("mac_roman"):
        sys.exit(f"{label} is not a MacBinary {ftype}/{creator} file")


def _macbinary_crc16(header_124):
    """CRC-16/XMODEM over MacBinary II bytes 0..123 (what hcopy -m checks when version == 129)."""
    crc = 0
    for byte in header_124:
        crc ^= byte << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return crc


def apply_macbinary_icon_flags(data):
    """Set MacBinary II Finder icon/bundle flags from a Retro68 binary's own resource fork.

    Retro68's Rez emits fdFlags=0 on .bin outputs. Setting kHasCustomIcon (0x0400 -> byte 73 |= 0x04)
    when ICN# (-16455) exists and kHasBundle (0x2000 -> byte 73 |= 0x20) when BNDL exists makes
    Classic Mac Finder show each tool's custom icon without altering test fixtures lacking resources.
    """
    if len(data) < 128:
        return data
    dlen = int.from_bytes(data[83:87], "big")
    rlen = int.from_bytes(data[87:91], "big")
    rsrc_off = 128 + ((dlen + 127) // 128) * 128
    if rlen < 16 or rsrc_off + rlen > len(data):
        return data

    map_off = int.from_bytes(data[rsrc_off + 4:rsrc_off + 8], "big")
    map_len = int.from_bytes(data[rsrc_off + 12:rsrc_off + 16], "big")
    if map_off < 16 or map_len < 30 or map_off + map_len > rlen:
        return data

    map_abs = rsrc_off + map_off
    map_end = map_abs + map_len
    type_list_rel = int.from_bytes(data[map_abs + 24:map_abs + 26], "big")
    tlist = map_abs + type_list_rel
    if type_list_rel < 28 or tlist + 2 > map_end:
        return data

    num_types = (int.from_bytes(data[tlist:tlist + 2], "big") + 1) & 0xFFFF
    if tlist + 2 + num_types * 8 > map_end:
        return data

    has_bundle = False
    has_custom_icon = False
    for i in range(num_types):
        entry = tlist + 2 + i * 8
        rtype = data[entry:entry + 4]
        count = int.from_bytes(data[entry + 4:entry + 6], "big") + 1
        ref_rel = int.from_bytes(data[entry + 6:entry + 8], "big")
        refs = tlist + ref_rel
        if refs + count * 12 > map_end:
            continue
        if rtype == b"BNDL" and count >= 1:
            has_bundle = True
        elif rtype == b"ICN#":
            for j in range(count):
                res_id = int.from_bytes(data[refs + j * 12:refs + j * 12 + 2], "big", signed=True)
                if res_id == -16455:
                    has_custom_icon = True
                    break

    if not (has_bundle or has_custom_icon):
        return data

    hdr = bytearray(data[:128])
    if has_custom_icon:
        hdr[73] |= 0x04  # kHasCustomIcon (0x0400)
    if has_bundle:
        hdr[73] |= 0x20  # kHasBundle (0x2000)
    hdr[122], hdr[123] = 129, 129  # MacBinary II so hcopy -m reads updated flags + CRC
    hdr[124:126] = _macbinary_crc16(hdr[:124]).to_bytes(2, "big")
    return bytes(hdr) + data[128:]


def plan_files(m, manifest_dir, artifacts, host_mode, der, timezone=None):
    inputs = {k: Path(v).read_bytes() for k, v in artifacts.items()}
    return _plan_inputs(m, manifest_dir, inputs, host_mode, der, timezone)


def _plan_inputs(m, manifest_dir, inputs, host_mode, der, timezone):
    """[(folder, name, kind, payload, type, creator)] in manifest order; payload is bytes, or
    for MacBinary artifacts the raw MacBinary (decoded by hcopy -m)."""
    out = [("", TOP_READ_ME, "data", top_read_me(m), "TEXT", "ttxt")]
    if any(c.get("wizard_entry") is not None for c in m["components"]):
        digest = compute_tools_digest(m, {k: sha256_hex(v) for k, v in inputs.items()})
        out.append(("", WIZARD_INDEX, "data", wizard_index(m, tools_digest=digest), "TEXT", "ttxt"))
    wizard = m.get("wizard")
    if wizard is not None:
        wdata = inputs.get(wizard["artifact"])
        if wdata is None:
            print(f"note: artifact {wizard['artifact']!r} not given; :{wizard['name']} "
                  "is left off this disc")
        else:
            check_macbinary(wdata, wizard["type"], wizard["creator"], wizard["artifact"])
            wdata = apply_macbinary_icon_flags(wdata)
            out.append(("", wizard["name"], "macbinary", wdata, wizard["type"], wizard["creator"]))
            # Classic CD AutoStart accepts at most eleven bytes. Keep the descriptive
            # Finder name and hide the short launch target. Only the opted-in wrapper
            # adds the boot-block request, never this template or a manual insertion.
            if m["disc_version"] >= 9 and wizard["artifact"] == "setup-guest-tools":
                hidden = bytearray(wdata)
                hidden[73] |= 0x40
                hidden[122:124] = bytes([129, 129])
                hidden[124:126] = _macbinary_crc16(hidden[:124]).to_bytes(2, "big")
                out.append(("", "Start Setup", "macbinary", bytes(hidden), wizard["type"], wizard["creator"]))
    for c in m["components"]:
        for f in c["files"]:
            ftype, creator = f["type"], f["creator"]
            if "source" in f:
                raw = (manifest_dir / f["source"]).read_bytes()
                ending = f.get("line_endings", "cr")
                if ending != "binary":
                    raw = raw.decode("ascii").replace("\r\n", "\n").replace(
                        "\n", LINE_ENDINGS[ending]).encode("ascii")
                out.append((c["folder"], f["name"], "data", raw, ftype, creator))
            elif "artifact" in f:
                data = inputs.get(f["artifact"])
                if data is None:
                    print(f"note: artifact {f['artifact']!r} not given; {c['folder']}:{f['name']} "
                          "is left off this disc")
                    continue
                check_macbinary(data, ftype, creator, f["artifact"])
                data = apply_macbinary_icon_flags(data)
                out.append((c["folder"], f["name"], "macbinary", data, ftype, creator))
            else:
                if host_mode == "omit":
                    continue
                if host_mode == "template":
                    data = bytes(f["reserve_bytes"])
                else:
                    data = host_content(f["host"], der, timezone=timezone)
                    if len(data) > f["reserve_bytes"]:
                        sys.exit(f"{f['name']}: {len(data)} bytes exceeds reserve_bytes "
                                 f"{f['reserve_bytes']}")
                out.append((c["folder"], f["name"], "data", data, ftype, creator))
    return out


def run(cmd, env):
    subprocess.run(cmd, check=True, env=env, stdout=subprocess.DEVNULL)


def verify_image(disc, m, planned, template):
    """Read the finished image back with the read-only HFS reader and check every planned file
    is at its path with its type/creator, and (template) that host placeholders have exactly
    their reserve as one contiguous extent: the precondition guest_tools.rs relies on."""
    import io
    vol = hfs.HfsVolume(io.BytesIO(disc), base=apm_hfs_base(disc))
    if vol.volname != m["volume_name"]:
        sys.exit(f"self-check failed: volume name {vol.volname!r}")
    files, _folders = vol.catalog_records()
    by_path = {vol.path_of(r): r for r in files}
    reserves = {(c["folder"], f["name"]): f.get("reserve_bytes")
                for c in m["components"] for f in c["files"] if "host" in f}
    for folder, name, kind, data, ftype, creator in planned:
        key = (folder, name) if folder else (name,)
        rec = by_path.get(key)
        if rec is None or rec.ftype != ftype.encode("mac_roman") \
                or rec.creator != creator.encode("mac_roman"):
            sys.exit(f"self-check failed: {':'.join(key)} ({ftype}/{creator}) missing")
        if key == (WIZARD_INDEX,) and not (rec.fd_flags & 0x4000):
            sys.exit(f"self-check failed: {WIZARD_INDEX} must be hidden (kIsInvisible)")
        if kind == "macbinary" and (rec.fd_flags >> 8) != data[73]:
            sys.exit(f"self-check failed: {':'.join(key)} Finder flags 0x{rec.fd_flags:04x} "
                     f"do not match MacBinary fdFlags_hi 0x{data[73]:02x}")
        if kind == "macbinary":
            forks = vol.read_fork(rec), vol.read_fork(rec, resource=True)
            if forks != macbinary_forks(data):
                sys.exit(f"self-check failed: {':'.join(key)} file forks differ from input")
        reserve = reserves.get((folder, name))
        if template and reserve is not None:
            if rec.dlen != reserve or len(rec.dext) != 1 \
                    or rec.dext[0][1] * vol.al_blk_siz < reserve:
                sys.exit(f"self-check failed: placeholder {folder}:{name} is not one extent "
                         f"of {reserve} bytes")


def apm_hfs_base(disc):
    """Byte offset of the one Apple_HFS partition in an APM image."""
    _count, parts = apm.parse(disc)
    hfs_parts = [p for p in parts if p.type == "Apple_HFS"]
    if len(hfs_parts) != 1:
        sys.exit(f"self-check failed: {len(hfs_parts)} Apple_HFS partitions")
    return hfs_parts[0].start * apm.BS


def build(out, m, manifest_dir, inputs, host_mode="fill", der=None, timezone=None):
    # Validate manifest, source files, MacBinary headers, and host reserves before requiring
    # hfsutils so input-validation paths fail closed identically even where hformat is absent.
    planned = _plan_inputs(m, manifest_dir, inputs, host_mode, der, timezone=timezone)
    for tool in ("hformat", "hmkdir", "hcopy", "hattrib", "hls", "humount"):
        if not shutil.which(tool):
            sys.exit(f"{tool} not found: brew install hfsutils (see Brewfile)")
    out.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="ns-guest-tools-") as tmp:
        t = Path(tmp)
        env = dict(os.environ, HOME=str(t))  # private $HOME/.hcwd (see module docstring)
        img = t / "disc.img"
        with open(img, "wb") as f:
            f.truncate(IMAGE_BYTES)
        run(["hformat", "-l", m["volume_name"], str(img)], env)
        for c in m["components"]:
            run(["hmkdir", ":" + c["folder"]], env)
        for folder, name, kind, data, ftype, creator in planned:
            dest = (":" + folder + ":" + name) if folder else (":" + name)
            src = t / "src.bin"
            src.write_bytes(data)
            if kind == "macbinary":
                # MacBinary carries both forks plus type/creator; hcopy -m decodes it.
                run(["hcopy", "-m", str(src), dest], env)
            else:
                run(["hcopy", "-r", str(src), dest], env)
                run(["hattrib", "-t", ftype, "-c", creator, dest], env)
        if any(folder == "" and name == WIZARD_INDEX for folder, name, *_ in planned):
            run(["hattrib", "+i", ":" + WIZARD_INDEX], env)
        listing = subprocess.run(["hls", "-lR"], check=True, env=env, capture_output=True,
                                 text=True).stdout
        run(["humount"], env)
        disc = apm.wrap_hfs_data_only(img.read_bytes(), name=m["volume_name"].encode("mac_roman"))
        verify_image(disc, m, planned, host_mode == "template")
        tmp_out = out.with_name(out.name + ".part")
        tmp_out.write_bytes(disc)
        os.replace(tmp_out, out)
    print(f"wrote {out} ({len(disc)} bytes, APM + HFS volume {m['volume_name']!r}, "
          f"disc version {m['disc_version']}, host files: {host_mode})")
    print(listing.rstrip())
    return disc, planned


def sha256_hex(data):
    return hashlib.sha256(data).hexdigest()


def write_bundle(bundle_dir, manifest_path, m, inputs, artifact_dir=None):
    """Template + manifest + record, the directory package-release.py ships as
    Contents/Resources/guest-tools and guest_tools.rs reads."""
    missing = sorted(known_artifacts(m) - set(inputs))
    if missing:
        sys.exit(f"a release bundle needs every artifact; missing: {', '.join(missing)}")
    # Custom manifests are for fixtures. Staging independently enforces the
    # shipped manifest, so custom templates cannot become release bundles.
    apps = None
    if m == load_manifest(DEFAULT_MANIFEST):
        check_release_inputs(inputs)
        apps = check_guest_apps(inputs, artifact_dir)
        # Feed the same normalized snapshot to both the wizard index and
        # bundle receipt. Never rewrite a caller's cached launchers.
        inputs = {k: release_macbinary(k, v) for k, v in inputs.items()}
    if bundle_dir.exists():
        shutil.rmtree(bundle_dir)  # never ship a stale file from an earlier bundle
    bundle_dir.mkdir(parents=True)
    template = bundle_dir / TEMPLATE_NAME
    disc, _ = build(template, m, manifest_path.parent, inputs, host_mode="template")
    manifest_bytes = manifest_path.read_bytes()
    (bundle_dir / "guest-tools.json").write_bytes(manifest_bytes)
    shutil.copyfile(LAUNCHER_NOTICE, bundle_dir / BUNDLE_NOTICE)
    if apps:
        (bundle_dir / APPS_NOTICE).write_bytes(apps[guest_apps.NOTICE])
        (bundle_dir / APPS_RECORD).write_bytes(apps[guest_apps.MANIFEST])
    artifact_hashes = {k: sha256_hex(v) for k, v in inputs.items()}
    tools_digest = compute_tools_digest(m, artifact_hashes)
    record = {
        "schema": BUNDLE_SCHEMA,
        "disc_version": m["disc_version"],
        "components": {c["id"]: c["version"] for c in m["components"]},
        "manifest_sha256": sha256_hex(manifest_bytes),
        "template": TEMPLATE_NAME,
        "template_sha256": sha256_hex(disc),
        "artifacts": artifact_hashes,
        "tools_digest": tools_digest,
    }
    (bundle_dir / BUNDLE_RECORD).write_text(json.dumps(record, indent=2, sort_keys=True) + "\n")
    print(f"bundle {bundle_dir}: template sha256 {record['template_sha256']}")
    return record


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--manifest", type=Path, default=DEFAULT_MANIFEST)
    ap.add_argument("--out", type=Path, help="complete disc image (default mode)")
    ap.add_argument("--template", action="store_true",
                    help="host files become zero placeholders (release template)")
    ap.add_argument("--release-bundle", action="store_true",
                    help="the release bundle with default paths: --template --bundle-dir "
                         f"{DEFAULT_BUNDLE_DIR} --artifact-dir {DEFAULT_LAUNCHER_DIR}")
    ap.add_argument("--bundle-dir", type=Path,
                    help="with --template: write template, manifest and bundle record here")
    ap.add_argument("--artifact", action="append", default=[], metavar="ID=PATH",
                    help="a build artifact named by the manifest (MacBinary)")
    ap.add_argument("--artifact-dir", type=Path,
                    help="directory holding built MacBinary artifacts named in ARTIFACT_FILENAMES")
    src = ap.add_mutually_exclusive_group()
    src.add_argument("--state-dir", type=Path,
                     help="bridge state directory holding sheepssl-ca.der")
    src.add_argument("--ca", type=Path, help="CA certificate, DER")
    src.add_argument("--without-ca", action="store_true",
                     help="leave host-generated files off; the launchers still fetch the CA "
                          "from the running bridge")
    lg = ap.add_mutually_exclusive_group()
    lg.add_argument("--launcher", type=Path,
                    help=f"same as --artifact {LAUNCHER_ARTIFACT}=PATH (make guest-tools-launcher)")
    lg.add_argument("--without-launcher", action="store_true",
                    help="build without the Install Certificate program")
    ap.add_argument("--print-fork-pins", action="store_true",
                    help="print candidate fork hashes from a clean default launcher build")
    a = ap.parse_args(argv)
    if a.print_fork_pins:
        print(candidate_forks())
        return
    if a.without_launcher and a.artifact_dir:
        sys.exit("cannot combine --artifact-dir with --without-launcher")
    artifact_dir = a.artifact_dir
    if a.release_bundle:
        a.template = True
        a.bundle_dir = a.bundle_dir or DEFAULT_BUNDLE_DIR
        if not a.launcher and not a.artifact and artifact_dir is None:
            artifact_dir = DEFAULT_LAUNCHER_DIR
    try:
        m = load_manifest(a.manifest)
    except ManifestError as exc:
        sys.exit(f"manifest {a.manifest}: {exc}")
    artifacts = {}
    for spec in a.artifact:
        key, sep, path = spec.partition("=")
        if not sep or not path:
            sys.exit(f"--artifact wants ID=PATH, got {spec!r}")
        artifacts[key] = Path(path)
    if a.launcher:
        artifacts[LAUNCHER_ARTIFACT] = a.launcher
    known = known_artifacts(m)
    if artifact_dir is not None:
        for key in sorted(known):
            if key in artifacts:
                continue
            filename = ARTIFACT_FILENAMES.get(key)
            if filename is None:
                sys.exit(f"--artifact-dir {artifact_dir}: no default filename registered for "
                         f"artifact {key!r}; pass --artifact {key}=PATH")
            candidate = artifact_dir / filename
            if not candidate.is_file():
                sys.exit(f"missing artifact {key} at {candidate} "
                         "(build with make -C SheepShaver guest-tools-launcher)")
            artifacts[key] = candidate
    for key, path in artifacts.items():
        if key not in known:
            sys.exit(f"--artifact {key}: the manifest names no such artifact")
        if not path.is_file():
            sys.exit(f"--artifact {key}: no file at {path}")
    # Hash, verify and stage one snapshot even if a concurrent build replaces files.
    inputs = {k: path.read_bytes() for k, path in artifacts.items()}
    refuse_test_builds(inputs)
    if artifact_dir is not None and not a.template and m == load_manifest(DEFAULT_MANIFEST):
        # A launcher directory from before the move holds older programs under the same names.
        check_guest_apps(inputs, artifact_dir,
                         overridden={spec.partition("=")[0] for spec in a.artifact})
    if a.template:
        if not a.bundle_dir or a.out:
            sys.exit("--template writes a release bundle: give --bundle-dir and not --out")
        write_bundle(a.bundle_dir, a.manifest, m, inputs, artifact_dir)
        return
    if not a.out:
        sys.exit("--out is required (or --template --bundle-dir)")
    if not a.launcher and not a.without_launcher and LAUNCHER_ARTIFACT not in artifacts:
        sys.exit("give --launcher BIN (make guest-tools-launcher) or --without-launcher")
    host_mode, der = "fill", None
    if a.without_ca:
        host_mode = "omit"
    else:
        der, path = ca_bytes(a.state_dir, a.ca)
        if der is None:
            sys.exit(f"no CA at {path}. Start a Mac once with SheepSSL on (the bridge creates the "
                     "CA), or pass --ca DER, or --without-ca.")
    if a.without_launcher:
        print("note: no Install Certificate program (--without-launcher); build it with "
              "make -C SheepShaver guest-tools-launcher")
    _, planned = build(a.out, m, a.manifest.parent, inputs, host_mode, der)
    if der:
        print("CA sha1={} md5={}".format(*fingerprints(der)))


if __name__ == "__main__":
    main()
