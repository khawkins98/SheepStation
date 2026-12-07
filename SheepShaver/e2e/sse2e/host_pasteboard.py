"""Private named host pasteboard for the clipboard lane (#3741).

The macOS general pasteboard is host-global: the person at the Mac, other lanes and
agents all share it, and an earlier version of this lane overwrote a user's clipboard.
This module therefore never touches the general pasteboard. Every call names a private
pasteboard (``NSPasteboard pasteboardWithName:``), and the lane boots the emulator with
``NS_CLIPBOARD_PASTEBOARD_NAME`` set to the same name, so the emulator imports from it.
It:
  * reports only the change count and each item's type and byte size, never contents;
  * writes only a harmless lane-generated token;
  * releases the private pasteboard when the lane ends (``release``).

Everything goes through `osascript -l JavaScript` (AppKit via JXA), so the harness
needs no PyObjC. Off macOS, or when osascript fails, calls raise Unavailable and the
lane reports UNMEASURED.
"""
from __future__ import annotations

import base64
import json
import re
import shutil
import struct
import subprocess
import uuid
import zlib
from dataclasses import dataclass

_STATE_JS = r"""
ObjC.import('AppKit');
function describe(pb) {
  var out = {changeCount: pb.changeCount, items: []};
  var items = pb.pasteboardItems;
  for (var i = 0; i < items.count; i++) {
    var it = items.objectAtIndex(i), ts = it.types;
    for (var j = 0; j < ts.count; j++) {
      var t = ts.objectAtIndex(j), d = it.dataForType(t);
      out.items.push({item: i, type: ObjC.unwrap(t), bytes: d.isNil() ? -1 : d.length});
    }
  }
  return JSON.stringify(out);
}
"""

_READ_JS = _STATE_JS + r"""
function run(argv) { return describe($.NSPasteboard.pasteboardWithName($(argv[0]))); }
"""

_RELEASE_JS = r"""
ObjC.import('AppKit');
function run(argv) {
  var pb = $.NSPasteboard.pasteboardWithName($(argv[0]));
  pb.clearContents;
  pb.releaseGlobally;
  return JSON.stringify({changeCount: 0, items: []});
}
"""

# The #3741 trigger: an RTF item (font runs, so the bridge builds 'styl') plus the
# same token as plain text, as a styled copy from a host text editor provides.
_WRITE_STYLED_JS = _STATE_JS + r"""
function run(argv) {
  var token = argv[1];
  var pb = $.NSPasteboard.pasteboardWithName($(argv[0]));
  pb.clearContents;
  var rtf = '{\\rtf1\\ansi{\\fonttbl\\f0\\fswiss Helvetica;}\\f0\\fs24 \\b ' + token + '\\b0}';
  pb.declareTypesOwner($([$.NSPasteboardTypeRTF, $.NSPasteboardTypeString]), null);
  pb.setDataForType($(rtf).dataUsingEncoding($.NSUTF8StringEncoding), $.NSPasteboardTypeRTF);
  pb.setStringForType($(token), $.NSPasteboardTypeString);
  return describe(pb);
}
"""


# #3741 trigger 2: plain text only (a long host copy is what hung the nested PutScrap).
_WRITE_PLAIN_JS = _STATE_JS + r"""
function run(argv) {
  var pb = $.NSPasteboard.pasteboardWithName($(argv[0]));
  pb.clearContents;
  pb.declareTypesOwner($([$.NSPasteboardTypeString]), null);
  pb.setStringForType($(argv[1]), $.NSPasteboardTypeString);
  return describe(pb);
}
"""

# A small lane-generated PNG (the bridge converts host images to 'PICT').
_WRITE_PNG_JS = _STATE_JS + r"""
function run(argv) {
  var pb = $.NSPasteboard.pasteboardWithName($(argv[0]));
  pb.clearContents;
  var data = $.NSData.alloc.initWithBase64EncodedStringOptions($(argv[1]), 0);
  pb.declareTypesOwner($([$.NSPasteboardTypePNG]), null);
  pb.setDataForType(data, $.NSPasteboardTypePNG);
  return describe(pb);
}
"""

# Guest -> host check: whether the private pasteboard's plain text contains the lane
# token. Returns only a boolean and a length, never the text.
_HAS_TOKEN_JS = r"""
ObjC.import('AppKit');
function run(argv) {
  var pb = $.NSPasteboard.pasteboardWithName($(argv[0]));
  var s = pb.stringForType($.NSPasteboardTypeString);
  if (s.isNil()) return JSON.stringify({changeCount: pb.changeCount, found: false, length: -1});
  var str = ObjC.unwrap(s);
  return JSON.stringify({changeCount: pb.changeCount, found: str.indexOf(argv[1]) >= 0,
                         length: str.length});
}
"""


class Unavailable(RuntimeError):
    """The host pasteboard cannot be driven here (not macOS, or osascript failed)."""


@dataclass(frozen=True)
class PasteboardState:
    change_count: int
    items: tuple[tuple[int, str, int], ...]  # (item index, type, byte size)

    def to_dict(self) -> dict:
        return {"change_count": self.change_count,
                "items": [{"item": i, "type": t, "bytes": b} for i, t, b in self.items]}


def _run(script: str, *args: str) -> PasteboardState:
    if shutil.which("osascript") is None:
        raise Unavailable("osascript not found: the host pasteboard lane needs macOS")
    proc = subprocess.run(["osascript", "-l", "JavaScript", "-e", script, *args],
                          capture_output=True, text=True, timeout=30)
    if proc.returncode != 0:
        raise Unavailable(f"osascript failed ({proc.returncode}): {proc.stderr.strip()[:200]}")
    try:
        raw = json.loads(proc.stdout)
        items = tuple((int(e["item"]), str(e["type"]), int(e["bytes"])) for e in raw["items"])
        return PasteboardState(int(raw["changeCount"]), items)
    except (ValueError, KeyError, TypeError) as exc:
        raise Unavailable(f"unreadable pasteboard description: {exc}") from exc


_NAME_RE = re.compile(r"[A-Za-z0-9._-]{1,64}")
GENERAL_NAMES = frozenset({"Apple CFPasteboard general", "com.apple.pasteboard.general"})


def private_name(tag: str) -> str:
    """A fresh private pasteboard name, valid for NS_CLIPBOARD_PASTEBOARD_NAME."""
    return f"com.sheepstation.e2e.{tag}.{uuid.uuid4().hex[:12]}"


def _check(name: str) -> str:
    # Same bound the emulator enforces (clip_macosx64.mm ClipInit); and never the
    # general pasteboard, whatever it is called.
    if not _NAME_RE.fullmatch(name) or name in GENERAL_NAMES or "general" in name.lower():
        raise ValueError(f"not a private pasteboard name: {name!r}")
    return name


def state(name: str) -> PasteboardState:
    """Change count plus item types and sizes of private pasteboard `name`; never contents."""
    return _run(_READ_JS, _check(name))


def write_styled_token(name: str, token: str) -> PasteboardState:
    """Replace private pasteboard `name` with `token` as RTF (Helvetica, bold) plus plain text."""
    if not token.isascii() or not token.isalnum():
        raise ValueError("token must be ASCII alphanumeric (it is embedded in RTF unescaped)")
    return _run(_WRITE_STYLED_JS, _check(name), token)


def write_plain(name: str, text: str) -> PasteboardState:
    """Replace private pasteboard `name` with lane-generated plain `text` (ASCII only)."""
    if not text.isascii() or not text.isprintable():
        raise ValueError("plain text must be printable ASCII (lane-generated)")
    return _run(_WRITE_PLAIN_JS, _check(name), text)


def _png(width: int, height: int) -> bytes:
    """A deterministic RGB gradient PNG, built without image libraries."""
    rows = b"".join(
        b"\x00" + b"".join(bytes(((x * 4) % 256, (y * 5) % 256, (x + y) % 256)) for x in range(width))
        for y in range(height))

    def chunk(kind: bytes, body: bytes) -> bytes:
        return (struct.pack(">I", len(body)) + kind + body +
                struct.pack(">I", zlib.crc32(kind + body) & 0xffffffff))
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) +
            chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


def write_image(name: str, width: int = 64, height: int = 48) -> PasteboardState:
    """Replace private pasteboard `name` with a small lane-generated PNG."""
    if not (0 < width <= 512 and 0 < height <= 512):
        raise ValueError("image dimensions out of the lane's bound")
    return _run(_WRITE_PNG_JS, _check(name), base64.b64encode(_png(width, height)).decode())


@dataclass(frozen=True)
class TokenCheck:
    change_count: int
    found: bool
    length: int  # characters of plain text on the pasteboard, -1 when none


def has_token(name: str, token: str) -> TokenCheck:
    """Whether private pasteboard `name` holds plain text containing `token` (guest -> host)."""
    # Refuse the general pasteboard before probing the host, so the refusal holds on
    # every host (Linux CI has no osascript), as it does for the _run() callers.
    checked = _check(name)
    if not token.isascii() or not token.isalnum():
        raise ValueError("token must be ASCII alphanumeric")
    if shutil.which("osascript") is None:
        raise Unavailable("osascript not found: the host pasteboard lane needs macOS")
    proc = subprocess.run(["osascript", "-l", "JavaScript", "-e", _HAS_TOKEN_JS, checked, token],
                          capture_output=True, text=True, timeout=30)
    if proc.returncode != 0:
        raise Unavailable(f"osascript failed ({proc.returncode}): {proc.stderr.strip()[:200]}")
    try:
        raw = json.loads(proc.stdout)
        return TokenCheck(int(raw["changeCount"]), bool(raw["found"]), int(raw["length"]))
    except (ValueError, KeyError, TypeError) as exc:
        raise Unavailable(f"unreadable pasteboard description: {exc}") from exc


def release(name: str) -> None:
    """Clear and release private pasteboard `name` (best effort; it holds only lane tokens)."""
    _run(_RELEASE_JS, _check(name))
