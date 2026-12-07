"""Path-independent build identity for a thin 64-bit Mach-O executable (#1957).

WHAT THIS IS FOR
----------------
`binary_sha256` / `binary_md5` hash the whole file.  Since #1957 a clean rebuild of one
commit in the SAME directory reproduces that sha256 exactly (the compile timestamp and the
per-object mtimes ld64 wrote into the debug map were removed).  What a whole-file hash still
cannot survive is a rebuild in a DIFFERENT directory: with `-g`, ld64 writes the absolute
path of every object file and source directory into the symbol table (N_OSO / N_SO stabs).
Those strings change the string-table size, which moves every later __LINKEDIT offset, which
changes the output-content-derived LC_UUID and the ad-hoc code signature.  None of that is
loaded or executed; it exists so atos / dsymutil / lldb can find the debug info, and removing
it (`-Wl,-oso_prefix`) was measured to break atos and dsymutil file:line lookup outside the
build directory, so it is kept.

`build_identity` hashes what dyld maps and runs instead, so two builds of the same sources
with the same toolchain and flags agree even from different checkout paths.

SCHEME `macho-loaded-v1` (a change to any rule below must take a new scheme name)
----------------------------------------------------------------------------------
sha256 over, in file order:
  * the mach_header fields magic, cputype, cpusubtype, filetype, ncmds, flags;
  * every load command, with these EXCLUDED because their bytes are path- or
    signature-derived rather than loaded content:
      - LC_UUID            (hash of the whole output, including the debug map)
      - LC_CODE_SIGNATURE  (signs every page, including the debug map)
      - LC_SYMTAB          (symbol + string table: holds the N_OSO/N_SO paths)
      - __LINKEDIT's segment command (its size tracks the string table)
    For each of those only the command number is hashed, so adding or removing one still
    changes the identity.  LC_DYSYMTAB contributes its symbol-range counts and the indirect
    symbol table bytes, not its file offsets.  Commands that point into __LINKEDIT
    (chained fixups, exports trie, function starts, data-in-code, dyld info) contribute
    their SIZE and the BYTES they point at, never the file offset;
  * every section of every other segment: its header and, unless it is zero-fill, its
    file contents.  This covers __TEXT code/constants and all of __DATA*.

WHAT IT DOES NOT ESTABLISH
--------------------------
  * Not symbol names or debug info: two binaries that differ only in a local symbol name or
    a DWARF path share an identity.  That is the point, and also its limit.
  * Not the runtime image: dylibs are identified by install name and version fields in
    their load commands, not by the libraries' own bytes (Homebrew SDL3 etc. can change
    under an identical identity).
  * Not source provenance: same identity means same loaded bytes, not "built from commit X".
    Use `src_tree_hash` / `git_head` for that.
  * Fat (universal) binaries, 32-bit Mach-O and ELF are UNMEASURED, not hashed some other
    way.  Upstream Linux builds therefore report no identity.
"""

from __future__ import annotations

import hashlib
import struct
from dataclasses import dataclass
from pathlib import Path

SCHEME = "macho-loaded-v1"

MH_MAGIC_64 = 0xFEEDFACF
LC_SEGMENT_64 = 0x19
LC_SYMTAB = 0x2
LC_DYSYMTAB = 0xB
LC_UUID = 0x1B
LC_CODE_SIGNATURE = 0x1D
LC_DYLD_INFO = 0x22
LC_DYLD_INFO_ONLY = 0x80000022
# linkedit_data_command: {cmd, cmdsize, dataoff, datasize}.  LC_CODE_SIGNATURE shares the
# layout but is excluded above.
LINKEDIT_DATA_CMDS = {
    0x1E,  # LC_SEGMENT_SPLIT_INFO
    0x26,  # LC_FUNCTION_STARTS
    0x29,  # LC_DATA_IN_CODE
    0x2B,  # LC_DYLIB_CODE_SIGN_DRS
    0x2E,  # LC_LINKER_OPTIMIZATION_HINT
    0x36,  # LC_ATOM_INFO
    0x80000033,  # LC_DYLD_EXPORTS_TRIE
    0x80000034,  # LC_DYLD_CHAINED_FIXUPS
}
EXCLUDED_CMDS = {LC_UUID: "LC_UUID", LC_CODE_SIGNATURE: "LC_CODE_SIGNATURE",
                 LC_SYMTAB: "LC_SYMTAB"}
S_ZEROFILL_TYPES = {0x1, 0xC, 0x12}  # S_ZEROFILL, S_GB_ZEROFILL, S_THREAD_LOCAL_ZEROFILL


class UnsupportedBinary(ValueError):
    """The input is not a thin little-endian 64-bit Mach-O; the identity is UNMEASURED."""


@dataclass(frozen=True)
class BuildIdentity:
    scheme: str
    sha256: str
    excluded: tuple[str, ...]

    @property
    def token(self) -> str:
        return f"{self.scheme}:{self.sha256}"


def _slice(data: bytes, off: int, size: int, what: str) -> bytes:
    if off < 0 or size < 0 or off + size > len(data):
        raise UnsupportedBinary(f"{what} [{off:#x}, +{size:#x}) lies outside the file")
    return data[off:off + size]


def compute_bytes(data: bytes) -> BuildIdentity:
    if len(data) < 32:
        raise UnsupportedBinary("file shorter than a mach_header_64")
    magic, cputype, cpusub, ftype, ncmds, sizeofcmds, flags, _ = struct.unpack_from(
        "<IiiIIIII", data, 0)
    if magic != MH_MAGIC_64:
        raise UnsupportedBinary(f"not a thin little-endian 64-bit Mach-O (magic {magic:#x})")
    h = hashlib.sha256()
    h.update(SCHEME.encode() + b"\0")
    h.update(struct.pack("<IiiIII", magic, cputype, cpusub, ftype, ncmds, flags))
    excluded: list[str] = []
    off = 32
    end = 32 + sizeofcmds
    if end > len(data):
        raise UnsupportedBinary("load commands run past the end of the file")
    for index in range(ncmds):
        if off + 8 > end:
            raise UnsupportedBinary(f"load command {index} runs past sizeofcmds")
        cmd, cmdsize = struct.unpack_from("<II", data, off)
        if cmdsize < 8 or off + cmdsize > end:
            raise UnsupportedBinary(f"load command {index} has bad cmdsize {cmdsize}")
        body = data[off:off + cmdsize]
        h.update(struct.pack("<I", cmd))
        if cmd in EXCLUDED_CMDS:
            excluded.append(EXCLUDED_CMDS[cmd])
        elif cmd == LC_SEGMENT_64:
            if cmdsize < 72:
                raise UnsupportedBinary(f"LC_SEGMENT_64 {index} is shorter than its header")
            segname = body[8:24].rstrip(b"\0")
            if segname == b"__LINKEDIT":
                excluded.append("__LINKEDIT segment command")
                h.update(segname)
            else:
                h.update(body)
                nsects = struct.unpack_from("<I", body, 64)[0]
                for s in range(nsects):
                    so = 72 + s * 80
                    if so + 80 > cmdsize:
                        raise UnsupportedBinary("section header runs past its segment command")
                    size, fileoff = struct.unpack_from("<QI", body, so + 40)
                    sflags = struct.unpack_from("<I", body, so + 64)[0]
                    if (sflags & 0xFF) not in S_ZEROFILL_TYPES and fileoff:
                        h.update(_slice(data, fileoff, size, "section"))
        elif cmd == LC_DYSYMTAB:
            # ilocalsym..nundefsym: six uint32 after cmd/cmdsize.  indirectsymoff/nindirect
            # are at +56/+60; the indirect table is 4 bytes per entry.
            h.update(body[8:32])
            indoff, nind = struct.unpack_from("<II", body, 56)
            h.update(struct.pack("<I", nind))
            if nind:
                h.update(_slice(data, indoff, nind * 4, "indirect symbol table"))
            excluded.append("LC_DYSYMTAB file offsets")
        elif cmd in LINKEDIT_DATA_CMDS:
            doff, dsize = struct.unpack_from("<II", body, 8)
            h.update(struct.pack("<I", dsize))
            h.update(_slice(data, doff, dsize, f"linkedit data of cmd {cmd:#x}"))
        elif cmd in (LC_DYLD_INFO, LC_DYLD_INFO_ONLY):
            for pair in range(5):
                doff, dsize = struct.unpack_from("<II", body, 8 + pair * 8)
                h.update(struct.pack("<I", dsize))
                if dsize:
                    h.update(_slice(data, doff, dsize, "dyld info"))
        else:
            h.update(body)
        off += cmdsize
    return BuildIdentity(SCHEME, h.hexdigest(), tuple(dict.fromkeys(excluded)))


def compute(path: Path | str) -> BuildIdentity:
    data = Path(path).read_bytes()
    try:
        return compute_bytes(data)
    except struct.error as exc:  # a short fixed-size command body: malformed, not a crash
        raise UnsupportedBinary(f"malformed load command: {exc}") from exc


def measure(path: Path | str) -> dict[str, object]:
    """Receipt-shaped result: MEASURED with the identity, or UNMEASURED with a reason."""
    p = Path(path)
    if not p.is_file():
        return {"status": "UNMEASURED", "scheme": SCHEME, "reason": "binary missing"}
    try:
        ident = compute(p)
    except UnsupportedBinary as exc:
        return {"status": "UNMEASURED", "scheme": SCHEME, "reason": str(exc)}
    return {"status": "MEASURED", "scheme": ident.scheme, "sha256": ident.sha256,
            "excludes": list(ident.excluded)}
