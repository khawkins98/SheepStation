#!/usr/bin/env python3
"""Scan offline PEF containers or PPC RAM dumps for PowerPC traceback tables.

Offline files and raw memory dumps only — this tool reads bytes from a file on
disk and NEVER mounts guest disk images or invokes emulator binaries.

Classic Mac OS CFM / PowerPC fragments (compiled with MPW/MrC/CodeWarrior)
place an Apple/IBM PowerOpen traceback table immediately after each function's
code:
  * 4-byte 0x00000000 sentinel
  * 8-byte fixed traceback header (version, lang, flags1..flags6)
  * optional parminfo word (when fixedparms or floatparms != 0)
  * optional tb_offset word (when flags1 & 0x20: distance from function start)
  * optional hand_mask word (when flags2 & 0x80: int_hndl)
  * optional ctl_info count + N words (when flags1 & 0x08: has_ctl)
  * optional name_len (uint16_be) + name bytes (when flags2 & 0x40: name_present)

scan_traceback_tables() is adapted from SamwiseMerriadoc/Copland-Revamped `cc3939ad`
(`.claude/skills/pef-analysis/scripts/tb_names.py`), with added bounds checks and metadata.
That part is under the MIT License, whose notice must stay with it:

Copyright (c) 2026 Copland OS Research Contributors

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
"""
from __future__ import annotations

import argparse
import json
import struct
import sys
from dataclasses import asdict, dataclass
from pathlib import Path

PEF_TAG1 = b"Joy!"
PEF_TAG2 = b"peff"
PEF_HEADER_SIZE = 40
PEF_SECTION_HEADER_SIZE = 28
PEF_SECTION_CODE = 0

LANG_NAMES = {
    0: "C",
    1: "Fortran",
    2: "Pascal",
    3: "Ada",
    4: "PL/I",
    5: "Basic",
    6: "Lisp",
    7: "Cobol",
    8: "Modula2",
    9: "C++",
    10: "RPG",
    11: "ExtendedPascal",
    12: "ExtendedFortran",
    13: "ObjectiveC",
    14: "Java",
    15: "Assembly",
}


@dataclass(frozen=True)
class TracebackFunc:
    func_offset: int
    tb_offset: int
    end_offset: int
    name: str
    lang: int
    lang_name: str
    section_index: int | None = None
    virtual_addr: int | None = None

    def contains(self, addr_or_offset: int, *, base: int = 0) -> bool:
        start = (self.virtual_addr if self.virtual_addr is not None else self.func_offset + base)
        end = start + (self.tb_offset - self.func_offset)
        return start <= addr_or_offset < end


def parse_pef_code_sections(blob: bytes) -> list[tuple[dict, bytes]]:
    """Return [(section_meta, section_bytes), ...] for every code section in a PEF."""
    if len(blob) < PEF_HEADER_SIZE or blob[:8] != PEF_TAG1 + PEF_TAG2:
        raise ValueError("not a PEF container (missing Joy!peff signature)")
    section_count = struct.unpack(">H", blob[32:34])[0]
    needed = PEF_HEADER_SIZE + section_count * PEF_SECTION_HEADER_SIZE
    if len(blob) < needed:
        raise ValueError(
            f"truncated PEF section table: need {needed} bytes, have {len(blob)}"
        )
    sections: list[tuple[dict, bytes]] = []
    for idx in range(section_count):
        off = PEF_HEADER_SIZE + idx * PEF_SECTION_HEADER_SIZE
        hdr = blob[off:off + PEF_SECTION_HEADER_SIZE]
        name_off, default_addr, total_size, unpacked_size, packed_size, container_off = (
            struct.unpack(">iIIIII", hdr[:24])
        )
        kind = hdr[24]
        if kind != PEF_SECTION_CODE:
            continue
        if container_off + packed_size > len(blob):
            raise ValueError(
                f"truncated PEF code section {idx}: offset={container_off} size={packed_size} "
                f"> file size={len(blob)}"
            )
        meta = {
            "index": idx,
            "name_offset": name_off,
            "default_addr": default_addr,
            "total_size": total_size,
            "unpacked_size": unpacked_size,
            "packed_size": packed_size,
            "container_offset": container_off,
        }
        sections.append((meta, blob[container_off:container_off + packed_size]))
    if not sections:
        raise ValueError("PEF container has no code section (kind=0)")
    return sections


def _is_plausible_name(raw: bytes) -> str | None:
    if not raw:
        return None
    try:
        text = raw.decode("ascii")
    except UnicodeDecodeError:
        return None
    if all(0x20 <= ord(ch) <= 0x7E for ch in text):
        return text
    return None


def scan_traceback_tables(
    code: bytes,
    *,
    section_index: int | None = None,
    base_addr: int | None = None,
) -> list[TracebackFunc]:
    """Scan a byte buffer (PEF code section or offline RAM dump) for PowerPC traceback tables."""
    funcs: list[TracebackFunc] = []
    n = len(code)
    i = 0
    while i <= n - 14:
        if code[i:i + 4] == b"\x00\x00\x00\x00":
            version, lang, f1, f2 = code[i + 4], code[i + 5], code[i + 6], code[i + 7]
            has_tboff = (f1 & 0x20) != 0
            has_ctl = (f1 & 0x08) != 0
            int_hndl = (f2 & 0x80) != 0
            name_present = (f2 & 0x40) != 0
            if version == 0 and lang < 16 and has_tboff and name_present:
                p = i + 12
                fixed_parms = code[i + 10]
                float_parms = code[i + 11] >> 1
                if fixed_parms or float_parms:
                    p += 4
                if p + 4 > n:
                    i += 4
                    continue
                tb_dist = struct.unpack(">I", code[p:p + 4])[0]
                p += 4
                if int_hndl:
                    p += 4
                if has_ctl:
                    if p + 4 > n:
                        i += 4
                        continue
                    ctl_count = struct.unpack(">I", code[p:p + 4])[0]
                    if ctl_count > 1024 or p + 4 + 4 * ctl_count > n:
                        i += 4
                        continue
                    p += 4 + 4 * ctl_count
                if p + 2 > n:
                    i += 4
                    continue
                name_len = struct.unpack(">H", code[p:p + 2])[0]
                if 0 < name_len < 300 and p + 2 + name_len <= n:
                    name = _is_plausible_name(code[p + 2:p + 2 + name_len])
                    if name is not None and 0 < tb_dist <= i:
                        func_start = i - tb_dist
                        end_off = (p + 2 + name_len + 3) & ~3
                        vaddr = None if base_addr is None else base_addr + func_start
                        funcs.append(
                            TracebackFunc(
                                func_offset=func_start,
                                tb_offset=i,
                                end_offset=end_off,
                                name=name,
                                lang=lang,
                                lang_name=LANG_NAMES.get(lang, f"lang-{lang}"),
                                section_index=section_index,
                                virtual_addr=vaddr,
                            )
                        )
                        i = max(end_off, i + 4)
                        continue
        i += 4
    return funcs


def scan_bytes(
    blob: bytes,
    *,
    mode: str = "auto",
    base_addr: int = 0,
) -> tuple[str, list[dict], list[TracebackFunc]]:
    """Scan bytes as PEF (`pef`), raw RAM/code (`raw`), or auto-detect (`auto`)."""
    if mode not in ("auto", "pef", "raw"):
        raise ValueError(f"unknown mode {mode!r}")
    is_pef = blob[:8] == PEF_TAG1 + PEF_TAG2
    resolved_mode = ("pef" if is_pef else "raw") if mode == "auto" else mode
    if resolved_mode == "pef":
        sections = parse_pef_code_sections(blob)
        metas: list[dict] = []
        all_funcs: list[TracebackFunc] = []
        for meta, sec_bytes in sections:
            metas.append(meta)
            all_funcs.extend(
                scan_traceback_tables(
                    sec_bytes,
                    section_index=meta["index"],
                    base_addr=meta["default_addr"],
                )
            )
        return "pef", metas, all_funcs
    metas = [{"index": None, "base_addr": base_addr, "len": len(blob)}]
    funcs = scan_traceback_tables(blob, section_index=None, base_addr=base_addr)
    return "raw", metas, funcs


def lookup_address(funcs: list[TracebackFunc], addr: int) -> tuple[TracebackFunc, int] | None:
    """Return (func, offset_into_func) if `addr` lies inside a scanned function's code."""
    for fn in funcs:
        start = fn.virtual_addr if fn.virtual_addr is not None else fn.func_offset
        size = fn.tb_offset - fn.func_offset
        if start <= addr < start + size:
            return fn, addr - start
    return None


def _parse_int(text: str) -> int:
    return int(text, 0)


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("input", type=Path, help="Offline PEF file or raw RAM/code dump")
    ap.add_argument("--mode", choices=("auto", "pef", "raw"), default="auto",
                    help="Input format (default: auto-detect Joy!peff vs raw dump)")
    ap.add_argument("--base", type=_parse_int, default=0,
                    help="Base address for raw RAM dump offsets (e.g. 0x00400000)")
    ap.add_argument("--lookup", type=_parse_int, default=None,
                    help="Resolve an address/PC inside the scanned image")
    ap.add_argument("--json", type=Path, default=None,
                    help="Write structured scan output JSON to path (or '-' for stdout)")
    args = ap.parse_args(argv)

    blob = args.input.read_bytes()
    try:
        kind, sections, funcs = scan_bytes(blob, mode=args.mode, base_addr=args.base)
    except ValueError as exc:
        print(f"pef_traceback_scan: {exc}", file=sys.stderr)
        return 2

    if args.lookup is not None:
        hit = lookup_address(funcs, args.lookup)
        if hit is None:
            print(f"0x{args.lookup:08x}\t<no matching traceback function>")
            return 1
        fn, rel = hit
        print(f"0x{args.lookup:08x}\t{fn.name}+0x{rel:x}\t(func=0x{(fn.virtual_addr if fn.virtual_addr is not None else fn.func_offset):08x})")
        return 0

    payload = {
        "mode": kind,
        "sections": sections,
        "functions": [asdict(f) for f in funcs],
    }
    if args.json is not None:
        encoded = json.dumps(payload, indent=2) + "\n"
        if str(args.json) == "-":
            sys.stdout.write(encoded)
        else:
            args.json.write_text(encoded)
    else:
        for fn in funcs:
            addr = fn.virtual_addr if fn.virtual_addr is not None else fn.func_offset
            print(f"0x{addr:08x}\t0x{fn.tb_offset:06x}\t{fn.lang_name}\t{fn.name}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
