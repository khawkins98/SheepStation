#!/usr/bin/env python3
"""ROM Variant Classifier Tool (#436 v02.13 derivation witness).

Audits arbitrary NewWorld Mac OS ROM files against the 88 planned compatibility
sites, categorizing every site into Category (a) exact match, Category (b) derived,
Category (c) drifted/unmapped, or Category (d) non-derivable.

Produces versioned, deterministic JSON reports (schema_version: "issue436-slice1-v1").

Exit codes:
  0: Admitted ROM (100% 88/88 matched, valid admission manifest)
  5: Valid NewWorld ROM, but un-admitted (drifted/unmapped sites present)
  1 or 2: Input error (file missing, empty, truncated, or undecodable)
"""

import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROM_INSPECT_BIN = Path(__file__).resolve().parents[1] / "rom-inspect/rom-inspect"
REPORT_SCHEMA = "issue436-slice1-v1"
NANOKERNEL_VERSION_WORD_OFFSET = 0x310004

def compute_sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()

def compute_md5(data: bytes) -> str:
    return hashlib.md5(data).hexdigest()

def compute_fnv1a64(data: bytes) -> str:
    value = 0xcbf29ce484222325
    for byte in data:
        value ^= byte
        value = (value * 0x100000001b3) & 0xffffffffffffffff
    return f"{value:016x}"

def read_be16(data: bytes, offset: int) -> int:
    return int.from_bytes(data[offset:offset + 2], "big")

def read_be32(data: bytes, offset: int) -> int:
    return int.from_bytes(data[offset:offset + 4], "big")

def _packed_bcd_byte(value: int):
    if value >> 4 > 9 or value & 0x0f > 9:
        return None
    return f"{value >> 4}{value & 0x0f}"

def inspect_nanokernel_version(decoded: bytes) -> dict:
    """Report the embedded version word without treating it as a full schema.

    The first two bytes are a packed-BCD version label in the measured parcels
    families.  The trailing 16 bits remain part of the raw identity fact; neither
    the label nor this one word is sufficient for admission.
    """
    if len(decoded) < NANOKERNEL_VERSION_WORD_OFFSET + 4:
        return {"status": "unavailable"}
    word = read_be32(decoded, NANOKERNEL_VERSION_WORD_OFFSET)
    major = _packed_bcd_byte((word >> 24) & 0xff)
    minor = _packed_bcd_byte((word >> 16) & 0xff)
    report = {
        "status": "measured" if major is not None and minor is not None else "unrecognized-label",
        "version_word_offset_hex": f"0x{NANOKERNEL_VERSION_WORD_OFFSET:08x}",
        "version_word_hex": f"0x{word:08x}",
        "version_label": f"v{major}.{minor}" if major is not None and minor is not None else None,
    }
    return report

def inspect_trampoline_elf(container: bytes) -> dict:
    """Report generic ELF facts without treating them as an admission schema.

    This deliberately proves only that one bounded ELF32/MSB/PPC executable can
    be parsed from the source container. Production still revalidates its exact
    versioned component geometry before loading it.
    """
    candidates = []
    search_from = 0
    while True:
        offset = container.find(b"\x7fELF", search_from)
        if offset < 0:
            break
        search_from = offset + 1
        if offset + 52 > len(container):
            continue
        elf = container[offset:]
        if (elf[4] != 1 or elf[5] != 2 or elf[6] != 1 or
                read_be16(elf, 16) != 2 or
                read_be16(elf, 18) != 20 or read_be32(elf, 20) != 1):
            continue
        phoff = read_be32(elf, 28)
        ehsize = read_be16(elf, 40)
        phentsize = read_be16(elf, 42)
        phnum = read_be16(elf, 44)
        if ehsize < 52 or phoff < ehsize or phentsize < 32 or phnum == 0 or phnum > 64:
            continue
        if phoff > len(elf) or phnum > (len(elf) - phoff) // phentsize:
            continue
        segments = []
        segment_values = []
        valid = True
        for index in range(phnum):
            ph = phoff + index * phentsize
            if read_be32(elf, ph) != 1:
                continue
            file_offset = read_be32(elf, ph + 4)
            vaddr = read_be32(elf, ph + 8)
            file_size = read_be32(elf, ph + 16)
            memory_size = read_be32(elf, ph + 20)
            flags = read_be32(elf, ph + 24)
            if (file_size > memory_size or file_offset > len(elf) or
                    file_size > len(elf) - file_offset):
                valid = False
                break
            segments.append({
                "file_offset_hex": f"0x{file_offset:08x}",
                "vaddr_hex": f"0x{vaddr:08x}",
                "file_size_bytes": file_size,
                "memory_size_bytes": memory_size,
                "flags": flags,
            })
            segment_values.append((file_offset, vaddr, file_size, memory_size, flags))
        if not valid or not segments:
            continue
        footprint = max(
            int(segment["file_offset_hex"], 16) + segment["file_size_bytes"]
            for segment in segments
        )
        candidate = {
            "container_offset_hex": f"0x{offset:08x}",
            "entry_hex": f"0x{read_be32(elf, 24):08x}",
            "file_size_bytes": footprint,
            "fnv1a64": compute_fnv1a64(elf[:footprint]),
            "load_segments": segments,
        }
        data_segments = [segment for segment in segment_values if segment[4] == 6]
        exec_segments = [segment for segment in segment_values if segment[4] == 5]
        if len(data_segments) == 1 and len(exec_segments) == 1:
            data_offset, data_vaddr, data_filesz, _, _ = data_segments[0]
            exec_offset, exec_vaddr, exec_filesz, _, _ = exec_segments[0]
            entry = read_be32(elf, 24)
            if exec_vaddr <= entry and entry - exec_vaddr <= exec_filesz - 24:
                entry_file = exec_offset + entry - exec_vaddr
                entry_words = [read_be32(elf, entry_file + i) for i in range(0, 24, 4)]
                entry_stub_valid = (
                    entry_words[0] == 0x7d6802a6 and
                    entry_words[1] == 0x48000009 and
                    entry_words[3] == 0x7c4802a6 and
                    entry_words[4] == 0x80420000 and
                    entry_words[5] == 0x8022fffc
                )
                candidate["entry_stub_status"] = (
                    "recognized" if entry_stub_valid else "unrecognized"
                )
                if entry_stub_valid:
                    launch_r2 = entry_words[2]
                    candidate["launch_r2_hex"] = f"0x{launch_r2:08x}"
                    if data_vaddr + 4 <= launch_r2:
                        r1_file = data_offset + launch_r2 - 4 - data_vaddr
                        if r1_file <= data_offset + data_filesz - 4:
                            candidate["initial_r1_hex"] = f"0x{read_be32(elf, r1_file):08x}"
            highest_end = max(vaddr + memsz for _, vaddr, _, memsz, _ in segment_values)
            candidate["ofci_shim_entry_hex"] = f"0x{(highest_end + 0xfff) & ~0xfff:08x}"
        candidates.append(candidate)

    if len(candidates) != 1:
        return {
            "status": "missing" if not candidates else "ambiguous",
            "candidate_count": len(candidates),
        }
    report = {"status": "unique", "candidate_count": 1}
    report.update(candidates[0])
    return report

def classify_rom_file(rom_path: Path, output_json: bool = False, json_out_path: Path = None) -> int:
    if not rom_path.is_file():
        print(f"Error: input file '{rom_path}' does not exist", file=sys.stderr)
        return 2

    raw_bytes = rom_path.read_bytes()
    file_size = len(raw_bytes)
    if file_size == 0:
        print(f"Error: input file '{rom_path}' is empty", file=sys.stderr)
        return 2

    # Check for compiled rom-inspect tool
    if not ROM_INSPECT_BIN.is_file():
        build_dir = ROM_INSPECT_BIN.parent
        subprocess.run(["make", "-C", str(build_dir)], check=True)

    # Determine input kind and compute real decoded SHA-256 with strict validation
    is_decoded_4mb = (file_size == 4 * 1024 * 1024)
    input_kind = "decoded-rom" if is_decoded_4mb else "rom-container"
    container_hash = compute_md5(raw_bytes) if not is_decoded_4mb else None

    decoded_bytes = None
    if is_decoded_4mb:
        decoded_bytes = raw_bytes
    else:
        with tempfile.NamedTemporaryFile(prefix="decoded_", suffix=".rom", delete=True) as tmp_dump:
            dump_res = subprocess.run(
                [str(ROM_INSPECT_BIN), str(rom_path), "--dump", tmp_dump.name],
                capture_output=True,
                text=True,
            )
            dump_file = Path(tmp_dump.name)
            if (dump_res.returncode == 0 and 
                dump_file.is_file() and 
                dump_file.stat().st_size == 4 * 1024 * 1024 and 
                "Decode:      ok" in dump_res.stdout):
                decoded_bytes = dump_file.read_bytes()

    if not decoded_bytes:
        print(f"Input error: DecodeROM failed to extract valid 4 MiB ROM image from '{rom_path}'", file=sys.stderr)
        return 1
    decoded_sha256 = compute_sha256(decoded_bytes)

    # Invoke rom-inspect --classify-rom
    res = subprocess.run(
        [str(ROM_INSPECT_BIN), str(rom_path), "--classify-rom"],
        capture_output=True,
        text=True,
    )

    # Check for input error (exit code 1 or 2 from rom-inspect)
    if res.returncode not in (0, 5):
        print(f"Input error: DecodeROM failed to process input file '{rom_path}' (code {res.returncode})", file=sys.stderr)
        if res.stderr:
            print(res.stderr.strip(), file=sys.stderr)
        return res.returncode

    # Parse stdout from rom-inspect
    stdout = res.stdout
    cat_a = 0
    cat_b = 0
    cat_c = 0
    cat_d = 0
    admission_status = "UN-ADMITTED"
    global_errors = []
    site_details = []

    site_regex = re.compile(r"^\s*\[([abcd])\]\s+site\s+(\S+)\s+space=(\S+)\s+exp_off=(\S+)\s+obs_off=(\S+)\s+diff=(\S+)\s+via=(.+)$")

    for line in stdout.splitlines():
        line_str = line.strip()
        if "Category (a) exact match:" in line_str:
            cat_a = int(line_str.split(":")[-1].strip())
        elif "Category (b) derived match:" in line_str:
            cat_b = int(line_str.split(":")[-1].strip())
        elif "Category (c) drifted/unmapped:" in line_str:
            cat_c = int(line_str.split(":")[-1].strip())
        elif "Category (d) non-derivable:" in line_str:
            cat_d = int(line_str.split(":")[-1].strip())
        elif "Admission status:" in line_str:
            admission_status = line_str.split(":")[-1].strip()
        elif "global error:" in line_str:
            global_errors.append(line_str.split("global error:")[-1].strip())
        else:
            match = site_regex.match(line)
            if match:
                cat, name, space, exp_off, obs_off, diff, via = match.groups()
                site_details.append({
                    "name": name,
                    "category": cat,
                    "address_space": space,
                    "expected_offset_hex": exp_off,
                    "observed_offset_hex": obs_off,
                    "preimage_diff": diff,
                    "derivation": via,
                    "status": "matched" if cat in ("a", "b") else ("missing" if diff == "missing-site" else ("non-derivable" if cat == "d" else "drifted")),
                })

    total_sites = len(site_details)
    matched_sites = cat_a + cat_b
    coverage_percent = round((matched_sites / float(total_sites)) * 100.0, 2)

    adb_completion_offset = None
    for site in site_details:
        if (site["name"] == "adb-native-completion" and
                site["observed_offset_hex"] != "unmapped"):
            adb_completion_offset = site["observed_offset_hex"]
            break

    report = {
        "schema_version": REPORT_SCHEMA,
        "provenance": {
            "file_path": str(rom_path.name),
            "file_size_bytes": file_size,
            "input_kind": input_kind,
            "decoded_sha256": decoded_sha256,
            "container_hash": container_hash,
        },
        "artifact_identity": {
            "decoded_header_word": f"0x{read_be32(decoded_bytes, 0):08x}",
            "adb_completion_offset": adb_completion_offset,
            "nanokernel": inspect_nanokernel_version(decoded_bytes),
            "trampoline": inspect_trampoline_elf(raw_bytes) if not is_decoded_4mb else {
                "status": "not-in-source",
                "candidate_count": 0,
            },
        },
        "summary": {
            "total_sites": total_sites,
            "matched_sites": matched_sites,
            "category_a_exact": cat_a,
            "category_b_derived": cat_b,
            "category_c_drifted": cat_c,
            "category_d_non_derivable": cat_d,
            "global_errors": global_errors,
            "coverage_percent": coverage_percent,
            "admission_status": admission_status,
        },
        "site_details": site_details,
    }

    if json_out_path:
        json_out_path.write_text(json.dumps(report, indent=2) + "\n")

    if output_json:
        print(json.dumps(report, indent=2))
    else:
        print(f"=== ROM Variant Classification Report (schema: {REPORT_SCHEMA}) ===")
        print(f"Input file:          {rom_path.name} ({file_size} bytes)")
        print(f"Input kind:          {input_kind}")
        print(f"Decoded SHA-256:     {decoded_sha256}")
        print(f"Decoded header:      {report['artifact_identity']['decoded_header_word']}")
        nanokernel = report["artifact_identity"]["nanokernel"]
        print(f"NanoKernel version:  {nanokernel['version_word_hex']} "
              f"({nanokernel['version_label'] or 'unrecognized label'})")
        print(f"ADB completion:      {adb_completion_offset or 'unmapped'}")
        trampoline = report["artifact_identity"]["trampoline"]
        if trampoline["status"] == "unique":
            print(f"Trampoline ELF:      {trampoline['file_size_bytes']} bytes, "
                  f"FNV-1a-64 {trampoline['fnv1a64']}")
        else:
            print(f"Trampoline ELF:      {trampoline['status']} "
                  f"({trampoline['candidate_count']} candidates)")
        print(f"Byte sites total:    {total_sites}")
        print(f"  Category (a) exact match:       {cat_a}")
        print(f"  Category (b) derived match:     {cat_b}")
        print(f"  Category (c) drifted/unmapped:  {cat_c}")
        print(f"  Category (d) non-derivable:     {cat_d}")
        print(f"Global errors:       {len(global_errors)}")
        print(f"Coverage score:      {coverage_percent}% ({matched_sites}/{total_sites})")
        print(f"Admission status:    {admission_status}")

    return 0 if admission_status == "ADMITTED" else 5

def main():
    parser = argparse.ArgumentParser(description="ROM Variant Classifier Tool (#436 v02.13 witness)")
    parser.add_argument("rom_file", type=Path, help="Path to Mac OS ROM file or container")
    parser.add_argument("--json", action="store_true", help="Output report in JSON format")
    parser.add_argument("--out", type=Path, help="Save JSON report to file path")
    args = parser.parse_args()

    sys.exit(classify_rom_file(args.rom_file, output_json=args.json, json_out_path=args.out))

if __name__ == "__main__":
    main()
