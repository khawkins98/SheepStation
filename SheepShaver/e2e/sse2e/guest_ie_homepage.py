"""Point IE5's home page at about:blank on a PRIVATE per-run clone (#3608, #3634).

WHY (technical): the installed Mac OS 9.2.2 productivity disk stores IE's home page as resource
'ICRP' 11358 (named `WWWHomePage`) in `System Folder:Preferences:Internet Preferences`, set to
`http://livepage.apple.com/`. IE5 fetches it at launch. Through slirp that fetch fails and IE
raises a modal "Security failure. The server reply is invalid." Error before the harness can
address the window (plain-HTTP `run_net_fetch_922` also pins `NS_SHEEPSSL=0` by default, #3757). 23 of 24 retained launch captures showed that Error (#3608). A live witness
on a clone carrying this edit (ee11ef34d, dumps/ns3634-tail-uKPz8mzK) opened an `about:blank`
document with no Error, and confirmed the same document again 3 s later.
WHY (plain): the lane used to press Return blindly to clear whatever IE showed first. The
Error was the lane's own doing (an unreachable home page), so remove its cause instead of
dismissing an unidentified dialog.

The edit replaces the existing resource payload in both forks (the file carries the same
resource-format image in its data fork and its resource fork; both were edited in the witness).
It rewrites only the resource's 4-byte length word and payload bytes, inside the existing
record. The shorter payload is zero-padded to the old record length. No catalog, allocation or
resource-map change. Each fork is re-parsed after the write.

What this does NOT establish:
* The meaning of the payload's first four bytes (zero on the disk read). The edit keeps them.
* That IE accepts any URL other than `about:blank` here. Only that value was booted.
* Anything about disks whose record is not the exact livepage value: those are refused, so the
  lane reports UNMEASURED instead of guessing.
"""
from __future__ import annotations

import hashlib
import importlib.util
import os
import sys
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[2] / "tools" / "core"
PREFS_PATH = "/System Folder/Preferences/Internet Preferences"
RESOURCE = (b"ICRP", 11358)
RESOURCE_NAME = "WWWHomePage"
INSTALLED = b"http://livepage.apple.com/"
BLANK = b"about:blank"
FORKS = ("dataFork", "resourceFork")


class HomePageError(RuntimeError):
    """The clone has no editable home-page record of the known layout."""


def _payload(url: bytes) -> bytes:
    return b"\0" * 4 + bytes([len(url)]) + url


def _record(url: bytes) -> bytes:
    """The resource data record: a big-endian length word, then the payload."""
    payload = _payload(url)
    return len(payload).to_bytes(4, "big") + payload


def _parse_resource_fork():
    # The extractor imports ns_hfs_disk_receipt as a sibling module from tools/.
    if str(TOOLS) not in sys.path:
        sys.path.insert(0, str(TOOLS))
    spec = importlib.util.spec_from_file_location(
        "ns_extract_hfsplus_resource", TOOLS / "extract-hfsplus-resource.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module.parse_resource_fork, module.ExtractError


def _forks(image: Path) -> list[tuple[str, bytes, object]]:
    """(fork name, fork bytes, logical->physical span mapper) for both forks of the prefs file."""
    for entry in (TOOLS.parent / "diagnostics", TOOLS):
        if str(entry) not in sys.path:
            sys.path.insert(0, str(entry))
    import ns_hfs_disk_receipt as hfs  # noqa: PLC0415

    try:
        reader = hfs.Reader(image)
    except (OSError, hfs.ReceiptError) as exc:
        raise HomePageError(f"cannot open {image} as an HFS+ image: {exc}") from None
    try:
        try:
            _p, volume, _r = hfs.select_volume(reader, hfs.parse_apm(reader))
        except hfs.ReceiptError as exc:
            raise HomePageError(f"not a readable HFS+ image: {exc}") from None
        items = [i for i in volume.catalog_inventory() if i["path"] == PREFS_PATH]
        if len(items) != 1 or items[0]["type"] != "file":
            raise HomePageError(f"{PREFS_PATH!r} not found")
        out = []
        for kind in FORKS:
            info = items[0][kind]
            if info["extentCoverage"] != "full":
                raise HomePageError(f"{kind} needs extents-overflow records")
            fork = hfs.Fork(info["size"], info["totalBlocks"],
                            [hfs.Extent(a, c) for a, c in info["extents"]])
            data = volume.read_fork(fork, f"Internet Preferences {kind}")
            # Span mapping is extent arithmetic only; it does not read the closed reader.
            out.append((kind, data, lambda a, b, f=fork, k=kind: volume.fork_physical_spans(f, a, b, k)))
        return out
    finally:
        reader.close()


def _plan(image: Path, expected_url: bytes) -> list[tuple[str, int]]:
    """(fork, physical image offset of the record) for each fork, refusing anything unexpected.

    The HFS+ reader raises ReceiptError (a ValueError) from catalog, fork and extent reads.
    Convert it here so the lane reports UNMEASURED; an unreadable record is missing evidence,
    not an emulator failure.
    """
    try:
        return _plan_checked(image, expected_url)
    except HomePageError:
        raise
    except (ValueError, KeyError, TypeError) as exc:
        raise HomePageError(f"unreadable home-page record in {image}: {exc}") from None


def _plan_checked(image: Path, expected_url: bytes) -> list[tuple[str, int]]:
    parse, extract_error = _parse_resource_fork()
    plans = []
    for kind, data, physical in _forks(image):
        try:
            selected = parse(data, *RESOURCE)
        except extract_error as exc:
            raise HomePageError(f"{kind}: {exc}") from None
        if selected["name"] != RESOURCE_NAME or selected["payload"] != _payload(expected_url):
            raise HomePageError(f"{kind}: 'ICRP' 11358 is not {RESOURCE_NAME}="
                                f"{expected_url.decode()}; refusing to edit")
        at = selected["map"]["dataOffset"] + selected["dataOffset"]
        spans = physical(at, at + len(_record(INSTALLED)))
        # One contiguous run keeps the write to a single seek. A record split across extents
        # was not seen on the disk read; refuse it rather than add an untested path.
        if len(spans) != 1:
            raise HomePageError(f"{kind}: home-page record spans {len(spans)} extents")
        plans.append((kind, spans[0]["start"]))
    return plans


def apply_blank(clone: Path, *, source: Path) -> dict:
    """Write about:blank into the clone's home-page record and return the receipt.

    Refuses to edit ``source``. The source must carry the same record at the same physical
    offsets, which also proves the clone was not already edited by someone else.
    """
    clone, source = Path(clone), Path(source)
    if clone.resolve() == source.resolve() or (clone.exists() and clone.samefile(source)):
        raise HomePageError("refusing to edit the source image in place; edit a private clone")
    slots = _plan(clone, INSTALLED)
    if slots != _plan(source, INSTALLED):
        raise HomePageError("clone and source home-page records differ")
    old, new = _record(INSTALLED), _record(BLANK).ljust(len(_record(INSTALLED)), b"\0")
    with open(clone, "r+b") as fh:
        for kind, offset in slots:
            fh.seek(offset)
            if fh.read(len(old)) != old:
                raise HomePageError(f"{kind}: image bytes at the record are not the record")
            fh.seek(offset)
            fh.write(new)
        fh.flush()
        os.fsync(fh.fileno())
    if [o for _k, o in _plan(clone, BLANK)] != [o for _k, o in slots]:
        raise HomePageError("home-page edit did not read back")
    return {"path": PREFS_PATH, "resource": "ICRP 11358", "name": RESOURCE_NAME,
            "before": INSTALLED.decode(), "after": BLANK.decode(),
            "offsets": {k: o for k, o in slots},
            "after_sha256": hashlib.sha256(new).hexdigest()[:16]}


def summary_token(edit: dict | None) -> str:
    """`ie_home=` for a verdict line: what the lane did to the clone's IE home page."""
    if edit is None:
        return "ie_home=as-installed"
    return f"ie_home=blank-on-clone(sha={edit['after_sha256']})"
