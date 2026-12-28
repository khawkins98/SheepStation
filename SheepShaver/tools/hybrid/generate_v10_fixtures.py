#!/usr/bin/env python3
"""Generate deterministic v1.0 frozen Hybrid Applications conformance fixtures.

Writes valid, malformed, and unsupported-version binary fixtures for:
  - Package format ('ShHM' 128 manifest v1.0, optional features 0x0001..0x0003,
    bounded 'cfrg' 0, MacBinary II, and SHSG v1 structural framing fixtures)
  - Guest-to-broker wire envelope (0xfe67 '[SHEEP-HYBRID]' + 40B BE header + inline payloads)
  - Generic zero-import WebAssembly module ABI v1.0 (sh_abi_version() == 0x00010000, exact export counts 6/7/8/9)
and writes fixtures/v1.0/contracts_v1_0.json with SHA-256 digests and overall
deterministic snapshot_sha256.
"""
from __future__ import annotations

import hashlib
import json
import struct
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[3]
FIXTURES_DIR = Path(__file__).resolve().parent / "fixtures" / "v1.0"

CONTRACT_DOCS = [
    "docs/hybrid/contracts/v1.0/guest-protocol.md",
    "docs/hybrid/contracts/v1.0/module-abi.md",
    "docs/hybrid/contracts/v1.0/package-format.md",
]

# Frozen v1.0 constants (mirror SheepShaver/src/include/hybrid_abi.h)
WIRE_PREFIX = b"[SHEEP-HYBRID]"
WIRE_HEADER_FMT = ">HHHHIIIIIIII"
WIRE_HEADER_LEN = 40
MAX_CHUNK_BYTES = 32768
MAX_STREAM_META_BYTES = 4096
POLL_MAX_CAP = 262144
TILE_WIDTH = 256
TILE_HEIGHT = 256

FEAT_VIEWPORT_TILES = 0x0001
FEAT_STREAMS = 0x0002

MANIFEST_MAGIC = b"SHM1"
MANIFEST_FMT = ">4sHHHHHHHHHHHHIIIIII32s32s64s32sII"
MANIFEST_LEN = 220

SHSG_MAGIC = b"SHSG"
SHSG_HDR_FMT = ">4sHHHHHH"
SHSG_HDR_LEN = 16
MODULE_ABI_V10 = 0x00010000

WASM_MAGIC = b"\x00asm\x01\x00\x00\x00"
I32 = 0x7F


def sha256_hex(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def uleb(n: int) -> bytes:
    assert n >= 0
    out = bytearray()
    while True:
        b = n & 0x7F
        n >>= 7
        if n:
            out.append(b | 0x80)
        else:
            out.append(b)
            return bytes(out)


def sleb_i32(n: int) -> bytes:
    out = bytearray()
    while True:
        b = n & 0x7F
        n >>= 7
        if (n == 0 and (b & 0x40) == 0) or (n == -1 and (b & 0x40) != 0):
            out.append(b)
            return bytes(out)
        out.append(b | 0x80)


def wasm_vec(items: list[bytes]) -> bytes:
    return uleb(len(items)) + b"".join(items)


def wasm_name(s: str) -> bytes:
    b = s.encode("ascii")
    return uleb(len(b)) + b


def wasm_section(sec_id: int, payload: bytes) -> bytes:
    return bytes([sec_id]) + uleb(len(payload)) + payload


def wasm_functype(params: list[int], results: list[int]) -> bytes:
    return bytes([0x60]) + wasm_vec([bytes([p]) for p in params]) + wasm_vec([bytes([r]) for r in results])


def build_wasm_module(
    *,
    include_import: bool = False,
    include_start: bool = False,
    include_memory_export: bool = True,
    include_render_tile: bool = False,
    include_stream_commit: bool = False,
    include_stream_export: bool = False,
    wrong_stream_commit_sig: bool = False,
    wrong_stream_export_sig: bool = False,
    omit_close: bool = False,
    abi_version: int = MODULE_ABI_V10,
    mem_min_pages: int = 1,
    mem_max_pages: int | None = 64,
    bad_magic: bool = False,
) -> bytes:
    types = [
        wasm_functype([], [I32]),                                            # 0: sh_abi_version
        wasm_functype([I32], [I32]),                                         # 1: sh_alloc / sh_close
        wasm_functype([I32, I32], []),                                       # 2: sh_free
        wasm_functype([I32, I32, I32, I32, I32, I32], [I32]),                # 3: sh_dispatch
    ]
    func_type_idxs = [0, 1, 2, 3, 1]
    render_idx = None
    if include_render_tile:
        types.append(wasm_functype([I32, I32, I32, I32, I32, I32, I32], [I32]))
        render_idx = len(func_type_idxs)
        func_type_idxs.append(len(types) - 1)
    stream_commit_idx = None
    if include_stream_commit:
        if wrong_stream_commit_sig:
            ti = 1
        else:
            types.append(wasm_functype([I32] * 8, [I32]))
            ti = len(types) - 1
        stream_commit_idx = len(func_type_idxs)
        func_type_idxs.append(ti)
    stream_export_idx = None
    if include_stream_export:
        if wrong_stream_export_sig:
            ti = 1
        else:
            types.append(wasm_functype([I32] * 5, [I32]))
            ti = len(types) - 1
        stream_export_idx = len(func_type_idxs)
        func_type_idxs.append(ti)
    start_local_idx = None
    if include_start:
        types.append(wasm_functype([], []))
        start_local_idx = len(func_type_idxs)
        func_type_idxs.append(len(types) - 1)

    out = bytearray(b"\x00BAD\x01\x00\x00\x00" if bad_magic else WASM_MAGIC)
    out += wasm_section(1, wasm_vec(types))

    import_func_offset = 0
    if include_import:
        imp_entry = wasm_name("env") + wasm_name("host_fn") + bytes([0x00]) + uleb(0)
        out += wasm_section(2, wasm_vec([imp_entry]))
        import_func_offset = 1

    out += wasm_section(3, wasm_vec([uleb(ti) for ti in func_type_idxs]))

    if mem_max_pages is None:
        mem_limits = bytes([0x00]) + uleb(mem_min_pages)
    else:
        mem_limits = bytes([0x01]) + uleb(mem_min_pages) + uleb(mem_max_pages)
    out += wasm_section(5, wasm_vec([mem_limits]))

    exports: list[bytes] = []
    if include_memory_export:
        exports.append(wasm_name("memory") + bytes([0x02]) + uleb(0))
    exports.append(wasm_name("sh_abi_version") + bytes([0x00]) + uleb(import_func_offset + 0))
    exports.append(wasm_name("sh_alloc") + bytes([0x00]) + uleb(import_func_offset + 1))
    exports.append(wasm_name("sh_free") + bytes([0x00]) + uleb(import_func_offset + 2))
    exports.append(wasm_name("sh_dispatch") + bytes([0x00]) + uleb(import_func_offset + 3))
    if not omit_close:
        exports.append(wasm_name("sh_close") + bytes([0x00]) + uleb(import_func_offset + 4))
    if render_idx is not None:
        exports.append(wasm_name("sh_render_tile") + bytes([0x00]) + uleb(import_func_offset + render_idx))
    if stream_commit_idx is not None:
        exports.append(wasm_name("sh_stream_commit") + bytes([0x00]) + uleb(import_func_offset + stream_commit_idx))
    if stream_export_idx is not None:
        exports.append(wasm_name("sh_stream_export") + bytes([0x00]) + uleb(import_func_offset + stream_export_idx))
    out += wasm_section(7, wasm_vec(exports))

    if include_start:
        assert start_local_idx is not None
        out += wasm_section(8, uleb(import_func_offset + start_local_idx))

    bodies = [
        bytes([0x00, 0x41]) + sleb_i32(abi_version) + bytes([0x0B]),  # sh_abi_version
        bytes([0x00, 0x41, 0x00, 0x0B]),                              # sh_alloc -> 0
        bytes([0x00, 0x0B]),                                          # sh_free
        bytes([0x00, 0x41, 0x00, 0x0B]),                              # sh_dispatch -> 0
        bytes([0x00, 0x41, 0x00, 0x0B]),                              # sh_close -> 0
    ]
    if render_idx is not None:
        bodies.append(bytes([0x00, 0x41, 0x00, 0x0B]))
    if stream_commit_idx is not None:
        bodies.append(bytes([0x00, 0x41, 0x00, 0x0B]))
    if stream_export_idx is not None:
        bodies.append(bytes([0x00, 0x41, 0x00, 0x0B]))
    if include_start:
        bodies.append(bytes([0x00, 0x0B]))
    code_items = [uleb(len(b)) + b for b in bodies]
    out += wasm_section(10, wasm_vec(code_items))
    return bytes(out)


def build_cfrg0(pef_length: int, name: bytes = b"MockApp") -> bytes:
    header = struct.pack(">7II", 0, 0, 1, 0, 0, 0, 0, 1)
    assert len(header) == 32
    pstr = bytes([len(name)]) + name
    pad_len = (-(42 + len(pstr))) % 4
    padded_name = pstr + (b"\x00" * pad_len)
    member_fixed = struct.pack(
        ">4sIIIIhBBIIIHH",
        b"pwpc", 0, 0, 0, 0, 0, 1, 1, 0, pef_length, 0, 0, 0,
    )
    assert len(member_fixed) == 40
    member_size = len(member_fixed) + 2 + len(padded_name)
    assert member_size % 4 == 0
    out = header + member_fixed + struct.pack(">H", member_size) + padded_name
    assert len(out) == 32 + member_size
    return out


def build_manifest(
    *,
    magic: bytes = MANIFEST_MAGIC,
    format_major: int = 1,
    format_minor: int = 0,
    header_len: int = MANIFEST_LEN,
    flags: int = 0,
    required_features: int = 0,
    optional_features: int = 0,
    min_sdk: tuple[int, int] = (1, 0),
    min_runtime: tuple[int, int] = (1, 0),
    module_abi: tuple[int, int] = (1, 0),
    pef_offset: int = 0,
    pef_length: int = 0,
    payload_offset: int = 0,
    payload_length: int = 0,
    requested_mem_mib: int = 16,
    requested_timeout_ms: int = 5000,
    pef_sha256: bytes = b"\x00" * 32,
    payload_sha256: bytes = b"\x00" * 32,
    package_id: bytes = b"com.example.mockapp",
    app_version: bytes = b"1.0.0",
    sig_offset: int = 0,
    sig_length: int = 0,
) -> bytes:
    pkg_field = package_id.ljust(64, b"\x00")[:64]
    ver_field = app_version.ljust(32, b"\x00")[:32]
    out = struct.pack(
        MANIFEST_FMT,
        magic, format_major, format_minor, header_len, flags,
        required_features, optional_features,
        min_sdk[0], min_sdk[1], min_runtime[0], min_runtime[1],
        module_abi[0], module_abi[1],
        pef_offset, pef_length, payload_offset, payload_length,
        requested_mem_mib, requested_timeout_ms,
        pef_sha256, payload_sha256, pkg_field, ver_field,
        sig_offset, sig_length,
    )
    assert len(out) == MANIFEST_LEN
    return out


def build_resource_fork(entries: list[tuple[bytes, int, int, bytes]]) -> bytes:
    data = bytearray()
    offsets: list[int] = []
    for _rtype, _rid, _attrs, payload in entries:
        offsets.append(len(data))
        data += struct.pack(">I", len(payload)) + payload

    ordered_types: list[bytes] = []
    for rtype, _rid, _attrs, _payload in entries:
        if rtype not in ordered_types:
            ordered_types.append(rtype)

    type_list = bytearray(struct.pack(">H", len(ordered_types) - 1))
    ref_cursor = 2 + 8 * len(ordered_types)
    refs = bytearray()
    for rtype in ordered_types:
        group = [(k, e) for k, e in enumerate(entries) if e[0] == rtype]
        type_list += struct.pack(">4sHH", rtype, len(group) - 1, ref_cursor)
        ref_cursor += 12 * len(group)
        for k, (_t, rid, attrs, _payload) in group:
            refs += struct.pack(">hhI4s", rid, -1, (attrs << 24) | offsets[k], bytes(4))

    type_list_off = 28
    name_list_off = type_list_off + len(type_list) + len(refs)
    rmap = bytearray(16 + 4 + 2) + struct.pack(">HHH", 0, type_list_off, name_list_off) + type_list + refs
    file_header = struct.pack(">IIII", 256, 256 + len(data), len(data), len(rmap))
    rmap[:16] = file_header
    return file_header + bytes(240) + bytes(data) + bytes(rmap)


def crc16_xmodem(buf: bytes) -> int:
    crc = 0
    for byte in buf:
        crc ^= byte << 8
        for _ in range(8):
            if crc & 0x8000:
                crc = ((crc << 1) ^ 0x1021) & 0xFFFF
            else:
                crc = (crc << 1) & 0xFFFF
    return crc


def build_macbinary_ii(
    name: bytes,
    ftype: bytes,
    creator: bytes,
    data_fork: bytes,
    rsrc_fork: bytes,
    *,
    corrupt_crc: bool = False,
) -> bytes:
    hdr = bytearray(128)
    hdr[0] = 0
    hdr[1] = len(name)
    hdr[2 : 2 + len(name)] = name
    hdr[65:69] = ftype
    hdr[69:73] = creator
    struct.pack_into(">I", hdr, 83, len(data_fork))
    struct.pack_into(">I", hdr, 87, len(rsrc_fork))
    hdr[122] = 129
    hdr[123] = 129
    crc = crc16_xmodem(bytes(hdr[:124]))
    if corrupt_crc:
        crc ^= 0xFFFF
    struct.pack_into(">H", hdr, 124, crc)

    def pad128(b: bytes) -> bytes:
        rem = (-len(b)) % 128
        return b + (b"\x00" * rem)

    return bytes(hdr) + pad128(data_fork) + pad128(rsrc_fork)


def build_shsg_v1(
    *,
    magic: bytes = SHSG_MAGIC,
    version: int = 1,
    alg: int = 1,
    publisher_id: bytes = b"org.example.Publisher_1",
    pubkey: bytes = b"\x04" + (b"\x11" * 32) + (b"\x22" * 32),
    der_sig: bytes = b"\x30\x06\x02\x01\x01\x02\x01\x01",
    reserved: int = 0,
    trailing: bytes = b"",
) -> bytes:
    hdr = struct.pack(
        SHSG_HDR_FMT,
        magic, version, alg, len(publisher_id), len(pubkey), len(der_sig), reserved,
    )
    return hdr + publisher_id + pubkey + der_sig + trailing


def build_wire_frame(
    *,
    prefix: bytes = WIRE_PREFIX,
    proto_major: int = 1,
    proto_minor: int = 0,
    op: int = 0x0001,
    flags: int = 0,
    boot_epoch: int = 0,
    session_id: int = 0,
    session_gen: int = 0,
    viewport_gen: int = 0,
    request_id: int = 0,
    doc_handle: int = 0,
    expected_rev: int = 0,
    declared_payload_len: int | None = None,
    payload: bytes = b"",
) -> bytes:
    plen = len(payload) if declared_payload_len is None else declared_payload_len
    hdr = struct.pack(
        WIRE_HEADER_FMT,
        proto_major, proto_minor, op, flags,
        boot_epoch, session_id, session_gen, viewport_gen,
        request_id, doc_handle, expected_rev, plen,
    )
    return prefix + hdr + payload


def generate_all() -> dict:
    FIXTURES_DIR.mkdir(parents=True, exist_ok=True)
    for sub in ("package", "wire", "module"):
        (FIXTURES_DIR / sub).mkdir(parents=True, exist_ok=True)

    mock_pef = b"SHMOCKPEF-V10-PAYLOAD"
    pef_len = len(mock_pef)
    pad_len = (-pef_len) % 8
    payload_offset = pef_len + pad_len
    assert payload_offset == 24

    wasm_valid_f0 = build_wasm_module()
    wasm_valid_f1 = build_wasm_module(include_render_tile=True)
    wasm_valid_f2 = build_wasm_module(include_stream_commit=True, include_stream_export=True)
    wasm_valid_f3 = build_wasm_module(
        include_render_tile=True, include_stream_commit=True, include_stream_export=True
    )

    data_fork = mock_pef + (b"\x00" * pad_len) + wasm_valid_f0
    pef_digest = hashlib.sha256(mock_pef).digest()
    payload_digest = hashlib.sha256(wasm_valid_f0).digest()

    manifest_valid = build_manifest(
        pef_length=pef_len,
        payload_offset=payload_offset,
        payload_length=len(wasm_valid_f0),
        pef_sha256=pef_digest,
        payload_sha256=payload_digest,
    )
    manifest_streams = build_manifest(
        optional_features=FEAT_STREAMS,
        pef_length=pef_len,
        payload_offset=payload_offset,
        payload_length=len(wasm_valid_f2),
        pef_sha256=pef_digest,
        payload_sha256=hashlib.sha256(wasm_valid_f2).digest(),
    )
    cfrg_valid = build_cfrg0(pef_len)
    cfrg_kwholefork = build_cfrg0(0)

    rsrc_valid = build_resource_fork([
        (b"cfrg", 0, 0, cfrg_valid),
        (b"ShHM", 128, 0, manifest_valid),
    ])
    rsrc_kwholefork = build_resource_fork([
        (b"cfrg", 0, 0, cfrg_kwholefork),
        (b"ShHM", 128, 0, manifest_valid),
    ])
    rsrc_no_manifest = build_resource_fork([
        (b"cfrg", 0, 0, cfrg_valid),
    ])

    flipped_pef = bytes([pef_digest[0] ^ 1]) + pef_digest[1:]
    flipped_payload = bytes([payload_digest[0] ^ 1]) + payload_digest[1:]

    fixture_specs: list[tuple[str, str, str, bytes]] = [
        # Package fixtures
        ("package/manifest_valid.bin", "package", "valid", manifest_valid),
        ("package/manifest_valid_streams.bin", "package", "valid", manifest_streams),
        ("package/manifest_bad_magic.bin", "package", "malformed",
         build_manifest(magic=b"SHM0", pef_length=pef_len, payload_offset=payload_offset,
                        payload_length=len(wasm_valid_f0), pef_sha256=pef_digest,
                        payload_sha256=payload_digest)),
        ("package/manifest_unsupported_version.bin", "package", "unsupported_version",
         build_manifest(format_major=2, format_minor=0, pef_length=pef_len,
                        payload_offset=payload_offset, payload_length=len(wasm_valid_f0),
                        pef_sha256=pef_digest, payload_sha256=payload_digest)),
        ("package/manifest_v04_rejected.bin", "package", "unsupported_version",
         build_manifest(format_major=0, format_minor=4, module_abi=(0, 4),
                        pef_length=pef_len, payload_offset=payload_offset,
                        payload_length=len(wasm_valid_f0), pef_sha256=pef_digest,
                        payload_sha256=payload_digest)),
        ("package/shsg_valid_framing.bin", "package", "valid", build_shsg_v1()),
        ("package/shsg_bad_magic.bin", "package", "malformed", build_shsg_v1(magic=b"SHS0")),
        ("package/shsg_bad_reserved.bin", "package", "malformed", build_shsg_v1(reserved=1)),
        ("package/shsg_bad_pubkey_prefix.bin", "package", "malformed",
         build_shsg_v1(pubkey=b"\x02" + (b"\x11" * 64))),
        ("package/shsg_trailing_bytes.bin", "package", "malformed",
         build_shsg_v1(trailing=b"\x00")),
        ("package/shsg_bad_publisher_id.bin", "package", "malformed",
         build_shsg_v1(publisher_id=b"bad id!")),
        ("package/manifest_unknown_opt_feature.bin", "package", "malformed",
         build_manifest(optional_features=0x0004, pef_length=pef_len,
                        payload_offset=payload_offset, payload_length=len(wasm_valid_f0),
                        pef_sha256=pef_digest, payload_sha256=payload_digest)),
        ("package/manifest_bad_header_len.bin", "package", "malformed",
         build_manifest(header_len=200, pef_length=pef_len, payload_offset=payload_offset,
                        payload_length=len(wasm_valid_f0), pef_sha256=pef_digest,
                        payload_sha256=payload_digest)),
        ("package/manifest_truncated.bin", "package", "malformed", manifest_valid[:100]),
        ("package/manifest_bad_package_id.bin", "package", "malformed",
         build_manifest(package_id=b"BAD ID!", pef_length=pef_len, payload_offset=payload_offset,
                        payload_length=len(wasm_valid_f0), pef_sha256=pef_digest,
                        payload_sha256=payload_digest)),
        ("package/manifest_pef_digest_mismatch.bin", "package", "malformed",
         build_manifest(pef_length=pef_len, payload_offset=payload_offset,
                        payload_length=len(wasm_valid_f0), pef_sha256=flipped_pef,
                        payload_sha256=payload_digest)),
        ("package/manifest_payload_digest_mismatch.bin", "package", "malformed",
         build_manifest(pef_length=pef_len, payload_offset=payload_offset,
                        payload_length=len(wasm_valid_f0), pef_sha256=pef_digest,
                        payload_sha256=flipped_payload)),
        ("package/cfrg_valid.bin", "package", "valid", cfrg_valid),
        ("package/cfrg_kwholefork_invalid.bin", "package", "malformed", cfrg_kwholefork),
        ("package/pkg_valid_data_fork.bin", "package", "valid", data_fork),
        ("package/pkg_valid_macbinary.bin", "package", "valid",
         build_macbinary_ii(b"MockApp", b"APPL", b"ShHT", data_fork, rsrc_valid)),
        ("package/pkg_macbinary_kwholefork_invalid.bin", "package", "malformed",
         build_macbinary_ii(b"MockApp", b"APPL", b"ShHT", data_fork, rsrc_kwholefork)),
        ("package/pkg_macbinary_bad_crc.bin", "package", "malformed",
         build_macbinary_ii(b"MockApp", b"APPL", b"ShHT", data_fork, rsrc_valid, corrupt_crc=True)),
        ("package/pkg_macbinary_missing_manifest.bin", "package", "malformed",
         build_macbinary_ii(b"MockApp", b"APPL", b"ShHT", data_fork, rsrc_no_manifest)),
        # Wire fixtures (all 14 v0.4 opcodes + streaming flags=1 + malformed/unsupported)
        ("wire/hello_valid.bin", "wire", "valid", build_wire_frame(op=0x0001, boot_epoch=0)),
        ("wire/open_begin_valid.bin", "wire", "valid",
         build_wire_frame(op=0x0002, boot_epoch=1,
                          payload=struct.pack(">IIII", 0x00100000, 220, pef_len, len(wasm_valid_f0)))),
        ("wire/open_chunk_valid.bin", "wire", "valid",
         build_wire_frame(op=0x0003, flags=1, boot_epoch=1, session_id=7, session_gen=3,
                          payload=struct.pack(">III", 0, 0x00101000, 4096))),
        ("wire/open_commit_valid.bin", "wire", "valid",
         build_wire_frame(op=0x0004, boot_epoch=1, session_id=7, session_gen=3)),
        ("wire/submit_valid.bin", "wire", "valid",
         build_wire_frame(op=0x0005, boot_epoch=1, session_id=7, session_gen=3,
                          request_id=42, doc_handle=1, expected_rev=5,
                          payload=struct.pack(">III", 0x1001, 0x00102000, 64))),
        ("wire/poll_valid.bin", "wire", "valid",
         build_wire_frame(op=0x0006, boot_epoch=1, session_id=7, session_gen=3,
                          payload=struct.pack(">II", 0x00110000, POLL_MAX_CAP))),
        ("wire/stream_begin_valid.bin", "wire", "valid",
         build_wire_frame(op=0x0007, flags=0, boot_epoch=1, session_id=7, session_gen=3,
                          doc_handle=1, payload=struct.pack(">IIII", 1, 65536, 0x00103000, 32))),
        ("wire/stream_begin_download_valid.bin", "wire", "valid",
         build_wire_frame(op=0x0007, flags=1, boot_epoch=1, session_id=7, session_gen=3,
                          doc_handle=1, payload=struct.pack(">IIII", 1, 0, 0x00103000, 32))),
        ("wire/stream_chunk_valid.bin", "wire", "valid",
         build_wire_frame(op=0x0008, flags=0, boot_epoch=1, session_id=7, session_gen=3,
                          payload=struct.pack(">IIII", 9, 0, 0x00104000, MAX_CHUNK_BYTES))),
        ("wire/stream_chunk_download_credit_valid.bin", "wire", "valid",
         build_wire_frame(op=0x0008, flags=1, boot_epoch=1, session_id=7, session_gen=3,
                          payload=struct.pack(">IIII", 9, 2, 0, 0))),
        ("wire/stream_commit_valid.bin", "wire", "valid",
         build_wire_frame(op=0x0009, flags=0, boot_epoch=1, session_id=7, session_gen=3,
                          doc_handle=1, payload=struct.pack(">II", 9, 0x00105000))),
        ("wire/stream_commit_download_valid.bin", "wire", "valid",
         build_wire_frame(op=0x0009, flags=1, boot_epoch=1, session_id=7, session_gen=3,
                          doc_handle=1, payload=struct.pack(">II", 9, 0x00105000))),
        ("wire/viewport_open_valid.bin", "wire", "valid",
         build_wire_frame(op=0x000A, boot_epoch=1, session_id=7, session_gen=3,
                          payload=struct.pack(">HHHH", 800, 600, 256, 2))),
        ("wire/tile_ack_valid.bin", "wire", "valid",
         build_wire_frame(op=0x000B, boot_epoch=1, session_id=7, session_gen=3,
                          payload=struct.pack(">II", 11, 2))),
        ("wire/cancel_valid.bin", "wire", "valid",
         build_wire_frame(op=0x000C, boot_epoch=1, session_id=7, session_gen=3,
                          payload=struct.pack(">I", 42))),
        ("wire/close_valid.bin", "wire", "valid",
         build_wire_frame(op=0x000D, boot_epoch=1, session_id=7, session_gen=3)),
        ("wire/render_tile_valid.bin", "wire", "valid",
         build_wire_frame(op=0x000E, boot_epoch=1, session_id=7, session_gen=3,
                          viewport_gen=11, request_id=77, doc_handle=1,
                          payload=struct.pack(">iiHH", 0, 0, TILE_WIDTH, TILE_HEIGHT))),
        ("wire/bad_prefix.bin", "wire", "malformed",
         build_wire_frame(prefix=b"[SHEEP-OTHER!]", op=0x0001)),
        ("wire/truncated.bin", "wire", "malformed",
         build_wire_frame(op=0x0001)[:-1]),
        ("wire/unsupported_version.bin", "wire", "unsupported_version",
         build_wire_frame(proto_major=2, proto_minor=0, op=0x0001)),
        ("wire/unsupported_v04_version.bin", "wire", "unsupported_version",
         build_wire_frame(proto_major=0, proto_minor=4, op=0x0001)),
        ("wire/length_mismatch.bin", "wire", "malformed",
         build_wire_frame(op=0x0002, boot_epoch=1, declared_payload_len=8, payload=b"")),
        ("wire/unknown_op.bin", "wire", "malformed",
         build_wire_frame(op=0x00FF, boot_epoch=1)),
        ("wire/stale_epoch.bin", "wire", "malformed",
         build_wire_frame(op=0x000D, boot_epoch=99, session_id=7, session_gen=3)),
        ("wire/open_begin_bad_manifest_len.bin", "wire", "malformed",
         build_wire_frame(op=0x0002, boot_epoch=1,
                          payload=struct.pack(">IIII", 0x00100000, 200, pef_len, len(wasm_valid_f0)))),
        ("wire/open_chunk_overflow.bin", "wire", "malformed",
         build_wire_frame(op=0x0003, flags=0, boot_epoch=1, session_id=7, session_gen=3,
                          payload=struct.pack(">III", 0, 0x00101000, MAX_CHUNK_BYTES + 1))),
        ("wire/stream_begin_meta_overflow.bin", "wire", "malformed",
         build_wire_frame(op=0x0007, flags=0, boot_epoch=1, session_id=7, session_gen=3,
                          payload=struct.pack(">IIII", 1, 1024, 0x00103000, MAX_STREAM_META_BYTES + 1))),
        ("wire/stream_begin_download_nonzero_total.bin", "wire", "malformed",
         build_wire_frame(op=0x0007, flags=1, boot_epoch=1, session_id=7, session_gen=3,
                          payload=struct.pack(">IIII", 1, 1024, 0x00103000, 0))),
        ("wire/stream_chunk_download_bad_credit.bin", "wire", "malformed",
         build_wire_frame(op=0x0008, flags=1, boot_epoch=1, session_id=7, session_gen=3,
                          payload=struct.pack(">IIII", 9, 5, 0, 0))),
        ("wire/stream_chunk_download_nonzero_buf.bin", "wire", "malformed",
         build_wire_frame(op=0x0008, flags=1, boot_epoch=1, session_id=7, session_gen=3,
                          payload=struct.pack(">IIII", 9, 1, 0x00104000, 0))),
        ("wire/poll_out_cap_overflow.bin", "wire", "malformed",
         build_wire_frame(op=0x0006, boot_epoch=1, session_id=7, session_gen=3,
                          payload=struct.pack(">II", 0x00110000, POLL_MAX_CAP + 1))),
        ("wire/viewport_bad_tile_size.bin", "wire", "malformed",
         build_wire_frame(op=0x000A, boot_epoch=1, session_id=7, session_gen=3,
                          payload=struct.pack(">HHHH", 800, 600, 128, 2))),
        ("wire/render_tile_bad_width_zero.bin", "wire", "malformed",
         build_wire_frame(op=0x000E, boot_epoch=1, session_id=7, session_gen=3,
                          viewport_gen=11, request_id=78, doc_handle=1,
                          payload=struct.pack(">iiHH", 0, 0, 0, 64))),
        ("wire/render_tile_bad_width_over.bin", "wire", "malformed",
         build_wire_frame(op=0x000E, boot_epoch=1, session_id=7, session_gen=3,
                          viewport_gen=11, request_id=79, doc_handle=1,
                          payload=struct.pack(">iiHH", 0, 0, TILE_WIDTH + 1, 64))),
        ("wire/render_tile_bad_height_over.bin", "wire", "malformed",
         build_wire_frame(op=0x000E, boot_epoch=1, session_id=7, session_gen=3,
                          viewport_gen=11, request_id=80, doc_handle=1,
                          payload=struct.pack(">iiHH", 0, 0, 64, TILE_HEIGHT + 1))),
        # Module ABI fixtures (feat=0/1/2/3 => 6/7/8/9 exports; sh_abi_version() == 0x00010000)
        ("module/valid_feat0_core.wasm", "module", "valid", wasm_valid_f0),
        ("module/valid_feat1_tiles.wasm", "module", "valid", wasm_valid_f1),
        ("module/valid_feat2_streams.wasm", "module", "valid", wasm_valid_f2),
        ("module/valid_feat3_tiles_streams.wasm", "module", "valid", wasm_valid_f3),
        ("module/invalid_unbounded_memory.wasm", "module", "malformed",
         build_wasm_module(mem_max_pages=None)),
        ("module/invalid_max_lt_min_memory.wasm", "module", "malformed",
         build_wasm_module(mem_min_pages=4, mem_max_pages=2)),
        ("module/invalid_has_import.wasm", "module", "malformed",
         build_wasm_module(include_import=True)),
        ("module/invalid_has_start.wasm", "module", "malformed",
         build_wasm_module(include_start=True)),
        ("module/invalid_missing_export.wasm", "module", "malformed",
         build_wasm_module(omit_close=True)),
        ("module/invalid_missing_memory.wasm", "module", "malformed",
         build_wasm_module(include_memory_export=False)),
        ("module/invalid_missing_stream_export.wasm", "module", "malformed",
         build_wasm_module(include_stream_commit=True, include_stream_export=False)),
        ("module/invalid_wrong_stream_commit_sig.wasm", "module", "malformed",
         build_wasm_module(include_stream_commit=True, include_stream_export=True,
                           wrong_stream_commit_sig=True)),
        ("module/invalid_wrong_stream_export_sig.wasm", "module", "malformed",
         build_wasm_module(include_stream_commit=True, include_stream_export=True,
                           wrong_stream_export_sig=True)),
        ("module/invalid_wrong_abi_version_v04.wasm", "module", "unsupported_version",
         build_wasm_module(abi_version=4)),
        ("module/invalid_bad_magic.wasm", "module", "malformed",
         build_wasm_module(bad_magic=True)),
    ]

    fixture_records = []
    counts = {"total": 0, "valid": 0, "malformed": 0, "unsupported_version": 0}
    for rel, category, classification, blob in sorted(fixture_specs, key=lambda item: item[0]):
        dst = FIXTURES_DIR / rel
        dst.write_bytes(blob)
        fixture_records.append({
            "path": rel,
            "category": category,
            "classification": classification,
            "bytes": len(blob),
            "sha256": sha256_hex(blob),
        })
        counts["total"] += 1
        counts[classification] += 1

    doc_records = []
    for rel_doc in sorted(CONTRACT_DOCS):
        raw = (REPO_ROOT / rel_doc).read_bytes()
        doc_records.append({
            "path": rel_doc,
            "bytes": len(raw),
            "sha256": sha256_hex(raw),
        })

    canonical_body = {
        "schema": "sheepstation.hybrid.contracts.v1.0",
        "contracts": {
            "package_format": "1.0",
            "guest_protocol": "1.0",
            "module_abi": "1.0",
        },
        "pinned_constants": {
            "gestalt_proto_selector": "0x53684862",
            "gestalt_caps_selector": "0x53684863",
            "gestalt_check_selector": "0x5368486b",
            "gestalt_proto_magic": "0x5348",
            "gestalt_caps_magic": "0x4859",
            "gestalt_check_salt": "0x53684862",
            "v10_proto_value": "0x53480100",
            "v10_cap_bits": "0x000f",
            "v10_caps_value": "0x4859000f",
            "v10_check_value": "0x4879496d",
            "wire_prefix": "[SHEEP-HYBRID]",
            "wire_header_bytes": 40,
            "max_chunk_bytes": MAX_CHUNK_BYTES,
            "max_stream_meta_bytes": MAX_STREAM_META_BYTES,
            "poll_max_cap_bytes": POLL_MAX_CAP,
            "upload_cap_default_bytes": 33554432,
            "upload_cap_stress_bytes": 134217728,
            "tile_width": TILE_WIDTH,
            "tile_height": TILE_HEIGHT,
            "tile_rgba8_bytes": 262144,
            "tile_max_in_flight": 2,
            "render_tile_opcode": "0x000e",
            "render_tile_payload_bytes": 12,
            "manifest_resource_type": "ShHM",
            "manifest_resource_id": 128,
            "manifest_bytes": 220,
            "cfrg_resource_id": 0,
            "module_abi_version": "0x00010000",
            "shsg_version": 1,
            "shsg_alg_p256_sha256": 1,
            "shsg_header_bytes": 16,
            "shsg_pubkey_bytes": 65,
            "optional_features": {
                "VIEWPORT_TILES": 1,
                "STREAMS": 2,
            },
            "export_counts_by_feature_mask": {
                "0": 6,
                "1": 7,
                "2": 8,
                "3": 9,
            },
            "error_codes": {
                "DISABLED": 1,
                "BAD_VERSION": 2,
                "MALFORMED": 3,
                "STALE_EPOCH": 4,
                "STALE_SESSION": 5,
                "BUSY": 6,
                "OVERFLOW": 7,
                "UNAPPROVED": 8,
                "FORBIDDEN_MEM": 9,
                "TIMEOUT": 10,
                "CANCELLED": 11,
                "INTERNAL": 12,
                "REVOKED": 13,
                "PENDING_APPROVAL": 14,
                "STALE_REV": 15,
                "WORKER_TRAP": 16,
                "WORKER_EXITED": 17,
                "QUOTA_EXCEEDED": 18,
                "NO_DATA": 19,
            },
            "poll_event_kinds": {
                "JOB_REPLY": 1,
                "JOB_ERROR": 2,
                "TILE_FRAME": 3,
                "STREAM_CREDIT": 4,
                "STREAM_CHUNK": 5,
                "OPEN_READY": 6,
                "SESSION_CLOSED": 7,
            },
        },
        "documents": doc_records,
        "fixtures": fixture_records,
    }
    digest_input = json.dumps(canonical_body, sort_keys=True, separators=(",", ":")).encode("utf-8")
    manifest = dict(canonical_body)
    manifest["counts"] = counts
    manifest["snapshot_sha256"] = sha256_hex(digest_input)

    out_path = FIXTURES_DIR / "contracts_v1_0.json"
    out_path.write_text(json.dumps(manifest, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    return manifest


if __name__ == "__main__":
    result = generate_all()
    print(f"wrote {result['counts']['total']} fixtures "
          f"(valid={result['counts']['valid']}, "
          f"malformed={result['counts']['malformed']}, "
          f"unsupported_version={result['counts']['unsupported_version']})")
    print(f"snapshot_sha256={result['snapshot_sha256']}")
