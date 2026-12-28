#!/usr/bin/env python3
"""Offline conformance tests for Hybrid Applications v1.0 frozen contracts and fixtures."""
from __future__ import annotations

import hashlib
import json
import re
import struct
import sys
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parents[1]
REPO_ROOT = HERE.parent.parent
HYBRID_DIR = HERE / "hybrid"
FIXTURES_DIR = HYBRID_DIR / "fixtures" / "v1.0"
SNAPSHOT_PATH = FIXTURES_DIR / "contracts_v1_0.json"

if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

from sheeplib import hfs  # noqa: E402

WIRE_PREFIX = b"[SHEEP-HYBRID]"
WIRE_HEADER_FMT = ">HHHHIIIIIIII"
MANIFEST_FMT = ">4sHHHHHHHHHHHHIIIIII32s32s64s32sII"
PKG_ID_RE = re.compile(r"^[a-z0-9][a-z0-9._-]{0,63}$")

MAX_CHUNK_BYTES = 32768
MAX_STREAM_META_BYTES = 4096
POLL_MAX_CAP = 262144
TILE_WIDTH = 256
TILE_HEIGHT = 256

FEAT_VIEWPORT_TILES = 0x0001
FEAT_STREAMS = 0x0002
FEAT_KNOWN_MASK = FEAT_VIEWPORT_TILES | FEAT_STREAMS

REQUIRED_WASM_EXPORTS = {
    "memory": 0x02,
    "sh_abi_version": 0x00,
    "sh_alloc": 0x00,
    "sh_free": 0x00,
    "sh_dispatch": 0x00,
    "sh_close": 0x00,
}

EXPECTED_PAYLOAD_LEN = {
    0x0001: 0,
    0x0002: 16,
    0x0003: 12,
    0x0004: 0,
    0x0005: 12,
    0x0006: 8,
    0x0007: 16,
    0x0008: 16,
    0x0009: 8,
    0x000A: 8,
    0x000B: 8,
    0x000C: 4,
    0x000D: 0,
    0x000E: 12,
}


def sha256_hex(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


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


def parse_manifest(blob: bytes) -> dict:
    if len(blob) != 220:
        raise ValueError(f"bad manifest len: {len(blob)}")
    fields = struct.unpack(MANIFEST_FMT, blob)
    (
        magic, fmt_maj, fmt_min, hdr_len, flags, req_feat, opt_feat,
        _min_sdk_maj, _min_sdk_min, _min_rt_maj, _min_rt_min,
        mod_maj, mod_min, pef_off, pef_len, pl_off, pl_len,
        req_mem_mib, req_timeout_ms, pef_sha, pl_sha,
        pkg_raw, ver_raw, sig_off, sig_len,
    ) = fields
    if magic != b"SHM1":
        raise ValueError("bad manifest magic")
    if (fmt_maj, fmt_min) != (1, 0):
        raise ValueError(f"unsupported manifest version {fmt_maj}.{fmt_min}")
    if hdr_len != 220:
        raise ValueError(f"bad header_len: {hdr_len}")
    if flags != 0:
        raise ValueError("nonzero flags")
    if req_feat != 0:
        raise ValueError("unknown required_features")
    if opt_feat & ~FEAT_KNOWN_MASK:
        raise ValueError(f"unknown optional_features: 0x{opt_feat:04x}")
    if pef_off != 0 or pef_len == 0:
        raise ValueError("invalid pef range")
    expected_pl_off = ((pef_len + 7) // 8) * 8
    if pl_off != expected_pl_off or pl_len == 0:
        raise ValueError("invalid payload alignment or length")
    if pl_off + pl_len > 0x7FFFFFFF:
        raise ValueError("payload end exceeds signed 32-bit fork bound")
    if req_mem_mib == 0 or req_timeout_ms == 0:
        raise ValueError("zero resource budget")
    if (mod_maj, mod_min) != (1, 0):
        raise ValueError("unsupported module ABI")
    if sig_len == 0:
        if sig_off != 0:
            raise ValueError("sig_offset must be 0 when sig_length is 0")
    else:
        if sig_len < 83 or sig_len > 225 or sig_off <= pl_off or sig_off + sig_len != pl_off + pl_len:
            raise ValueError("invalid SHSG v1 sig range")

    def parse_nul_ascii(raw: bytes) -> str:
        idx = raw.find(b"\x00")
        if idx == -1:
            text_bytes = raw
        else:
            if any(b != 0 for b in raw[idx:]):
                raise ValueError("non-zero byte after NUL terminator")
            text_bytes = raw[:idx]
        return text_bytes.decode("ascii")

    pkg_id = parse_nul_ascii(pkg_raw)
    if not PKG_ID_RE.match(pkg_id):
        raise ValueError(f"invalid package_id: {pkg_id!r}")
    app_ver = parse_nul_ascii(ver_raw)
    if not app_ver or any(not (0x21 <= ord(c) <= 0x7E) for c in app_ver):
        raise ValueError(f"invalid app_version: {app_ver!r}")

    canonical_digest = hashlib.sha256(blob[:212] + pef_sha + pl_sha).hexdigest()
    return {
        "pef_offset": pef_off,
        "pef_length": pef_len,
        "payload_offset": pl_off,
        "payload_length": pl_len,
        "pef_sha256": pef_sha.hex(),
        "payload_sha256": pl_sha.hex(),
        "package_id": pkg_id,
        "app_version": app_ver,
        "optional_features": opt_feat,
        "canonical_digest": canonical_digest,
    }


def parse_cfrg0(blob: bytes) -> int:
    if len(blob) < 32 + 44:
        raise ValueError("truncated cfrg 0")
    r1, r2, cur_ver, r3, r4, r5, r6, member_count = struct.unpack_from(">7II", blob, 0)
    if (r1, r2, r3, r4, r5, r6) != (0, 0, 0, 0, 0, 0) or cur_ver != 1:
        raise ValueError("unexpected cfrg 0 header")
    if member_count != 1:
        raise ValueError(f"unexpected cfrg 0 memberCount: {member_count}")
    (
        arch, _upd, _cv, _ov, _stk, _sub, _usage, where, offset, length,
        space_id, fork_kind, ext_count, member_size,
    ) = struct.unpack_from(">4sIIIIhBBIIIHHH", blob, 32)
    if arch != b"pwpc" or where != 1 or offset != 0:
        raise ValueError("unexpected cfrg 0 locator")
    if space_id != 0 or fork_kind != 0 or ext_count != 0:
        raise ValueError("unexpected cfrg 0 extension/space fields")
    if member_size < 44 or (member_size % 4) != 0:
        raise ValueError(f"invalid cfrg 0 memberSize: {member_size}")
    if 32 + member_size != len(blob):
        raise ValueError(f"cfrg 0 length mismatch: 32+{member_size} != {len(blob)}")
    name_len = blob[32 + 42]
    if 43 + name_len > member_size:
        raise ValueError("cfrg 0 Pascal name overflows memberSize")
    pad = blob[32 + 43 + name_len : 32 + member_size]
    if any(b != 0 for b in pad):
        raise ValueError("non-zero cfrg 0 trailing padding")
    if length == 0:
        raise ValueError("cfrg 0 kWholeFork (length == 0) is forbidden")
    return length


def parse_macbinary_ii(blob: bytes) -> tuple[bytes, bytes, bytes]:
    if len(blob) < 128:
        raise ValueError("truncated MacBinary II header")
    expected_crc = struct.unpack_from(">H", blob, 124)[0]
    actual_crc = crc16_xmodem(blob[:124])
    if expected_crc != actual_crc:
        raise ValueError("MacBinary II CRC-16 mismatch")
    ftype = blob[65:69]
    if ftype != b"APPL":
        raise ValueError(f"expected APPL type, got {ftype!r}")
    data_len = struct.unpack_from(">I", blob, 83)[0]
    rsrc_len = struct.unpack_from(">I", blob, 87)[0]
    data_padded = ((data_len + 127) // 128) * 128
    rsrc_padded = ((rsrc_len + 127) // 128) * 128
    if 128 + data_padded + rsrc_padded > len(blob):
        raise ValueError("truncated MacBinary II forks")
    data_fork = blob[128 : 128 + data_len]
    rsrc_fork = blob[128 + data_padded : 128 + data_padded + rsrc_len]
    return ftype, data_fork, rsrc_fork


def _count_resource_entries(rsrc_fork: bytes, target_type: bytes, target_id: int) -> int:
    _data_off, map_off, _data_len, map_len = struct.unpack_from(">IIII", rsrc_fork, 0)
    rmap = rsrc_fork[map_off : map_off + map_len]
    type_list_off = struct.unpack_from(">H", rmap, 24)[0]
    n_types = (struct.unpack_from(">H", rmap, type_list_off)[0] + 1) & 0xFFFF
    hits = 0
    for i in range(n_types):
        rtype, count, ref_off = struct.unpack_from(">4sHH", rmap, type_list_off + 2 + 8 * i)
        if rtype != target_type:
            continue
        for j in range(count + 1):
            rid = struct.unpack_from(">h", rmap, type_list_off + ref_off + 12 * j)[0]
            if rid == target_id:
                hits += 1
    return hits


def verify_package_forks(data_fork: bytes, rsrc_fork: bytes) -> dict:
    rsrcs = hfs.parse_resource_fork(rsrc_fork)
    if ("cfrg", 0) not in rsrcs:
        raise ValueError("missing 'cfrg' 0")
    if ("ShHM", 128) not in rsrcs:
        raise ValueError("missing 'ShHM' 128")
    if _count_resource_entries(rsrc_fork, b"ShHM", 128) != 1:
        raise ValueError("duplicate 'ShHM' 128")
    cfrg_len = parse_cfrg0(rsrcs[("cfrg", 0)][1])
    man = parse_manifest(rsrcs[("ShHM", 128)][1])
    if cfrg_len != man["pef_length"]:
        raise ValueError("cfrg 0 length != manifest pef_length")
    if man["payload_offset"] + man["payload_length"] != len(data_fork):
        raise ValueError("data fork length mismatch")
    pad = data_fork[man["pef_length"] : man["payload_offset"]]
    if any(b != 0 for b in pad):
        raise ValueError("non-zero alignment padding")
    if sha256_hex(data_fork[: man["pef_length"]]) != man["pef_sha256"]:
        raise ValueError("pef_sha256 mismatch")
    pl_start = man["payload_offset"]
    pl_end = pl_start + man["payload_length"]
    if sha256_hex(data_fork[pl_start:pl_end]) != man["payload_sha256"]:
        raise ValueError("payload_sha256 mismatch")
    return man


def parse_wire_frame(blob: bytes, *, current_epoch: int = 1) -> dict:
    if len(blob) < 14 or blob[:14] != WIRE_PREFIX:
        raise ValueError("bad wire prefix")
    if len(blob) < 54:
        raise ValueError("truncated wire header")
    (
        pmaj, pmin, op, flags, epoch, sid, sgen, vgen, rid, doc, _erev, plen
    ) = struct.unpack_from(WIRE_HEADER_FMT, blob, 14)
    if (pmaj, pmin) != (1, 0):
        raise ValueError(f"unsupported wire version {pmaj}.{pmin}")
    if len(blob) - 54 != plen:
        raise ValueError("wire payload_len mismatch")
    if op not in EXPECTED_PAYLOAD_LEN:
        raise ValueError(f"unknown op 0x{op:04x}")
    if op == 0x0001:
        if epoch != 0 and epoch != current_epoch:
            raise ValueError(f"stale boot_epoch {epoch} != {current_epoch}")
        if flags != 0:
            raise ValueError("HELLO must have flags=0")
    else:
        if epoch != current_epoch:
            raise ValueError(f"stale boot_epoch {epoch} != {current_epoch}")
    if plen != EXPECTED_PAYLOAD_LEN[op]:
        raise ValueError(f"bad payload len {plen} for op 0x{op:04x}")

    pl = blob[54:]
    if op in (0x0003, 0x0007, 0x0008, 0x0009):
        if flags & ~1:
            raise ValueError(f"invalid flags 0x{flags:04x}")
    elif flags != 0:
        raise ValueError(f"nonzero flags 0x{flags:04x}")

    if op == 0x0002:
        _addr, mlen, _pef_len, _pl_len = struct.unpack(">IIII", pl)
        if mlen != 220:
            raise ValueError(f"bad manifest_len {mlen}")
    elif op == 0x0003:
        _off, _addr, clen = struct.unpack(">III", pl)
        if clen == 0 or clen > MAX_CHUNK_BYTES:
            raise ValueError(f"bad open chunk len {clen}")
    elif op == 0x0005:
        _aop, _addr, rlen = struct.unpack(">III", pl)
        if rlen > MAX_CHUNK_BYTES:
            raise ValueError(f"bad submit req len {rlen}")
    elif op == 0x0006:
        _addr, cap = struct.unpack(">II", pl)
        if cap > POLL_MAX_CAP:
            raise ValueError(f"bad poll out_cap {cap}")
    elif op == 0x0007:
        _kind, total, _maddr, mlen = struct.unpack(">IIII", pl)
        if mlen > MAX_STREAM_META_BYTES:
            raise ValueError(f"bad stream meta len {mlen}")
        if (flags & 1) and total != 0:
            raise ValueError(f"download stream_begin must have total_bytes==0, got {total}")
    elif op == 0x0008:
        _sid, seq, addr, clen = struct.unpack(">IIII", pl)
        if flags & 1:
            if not (1 <= seq <= 4):
                raise ValueError(f"bad download grant_credits {seq}")
            if addr != 0 or clen != 0:
                raise ValueError("download credit grant must have addr=0 and len=0")
        elif clen == 0 or clen > MAX_CHUNK_BYTES:
            raise ValueError(f"bad stream chunk len {clen}")
    elif op == 0x000A:
        w, h, tile_size, max_inflight = struct.unpack(">HHHH", pl)
        if w == 0 or h == 0 or tile_size != 256 or not (1 <= max_inflight <= 2):
            raise ValueError("invalid viewport_open geometry")
    elif op == 0x000E:
        _x, _y, w, h = struct.unpack(">iiHH", pl)
        if not (1 <= w <= TILE_WIDTH) or not (1 <= h <= TILE_HEIGHT):
            raise ValueError(f"invalid render_tile dimensions {w}x{h}")

    return {
        "op": op,
        "flags": flags,
        "boot_epoch": epoch,
        "session_id": sid,
        "session_gen": sgen,
        "viewport_gen": vgen,
        "request_id": rid,
        "doc_handle": doc,
        "payload": pl,
    }


def _read_uleb(buf: bytes, pos: int) -> tuple[int, int]:
    val = 0
    shift = 0
    while True:
        if pos >= len(buf):
            raise ValueError("truncated uleb")
        b = buf[pos]
        pos += 1
        val |= (b & 0x7F) << shift
        if (b & 0x80) == 0:
            return val, pos
        shift += 7


def _read_sleb(buf: bytes, pos: int) -> tuple[int, int]:
    val = 0
    shift = 0
    while True:
        if pos >= len(buf):
            raise ValueError("truncated sleb")
        b = buf[pos]
        pos += 1
        val |= (b & 0x7F) << shift
        shift += 7
        if (b & 0x80) == 0:
            if shift < 32 and (b & 0x40):
                val |= -(1 << shift)
            return val, pos


def validate_wasm_module(blob: bytes, *, opt_features: int = 0) -> dict:
    if opt_features & ~FEAT_KNOWN_MASK:
        raise ValueError(f"unknown optional_features 0x{opt_features:04x}")
    if len(blob) < 8 or blob[:8] != b"\x00asm\x01\x00\x00\x00":
        raise ValueError("bad wasm magic/version")
    pos = 8
    types: list[tuple[list[int], list[int]]] = []
    func_types: list[int] = []
    memories: list[tuple[int, int | None]] = []
    exports: dict[str, tuple[int, int]] = {}
    code_bodies: list[bytes] = []
    while pos < len(blob):
        sec_id = blob[pos]
        pos += 1
        sec_len, pos = _read_uleb(blob, pos)
        sec_end = pos + sec_len
        if sec_end > len(blob):
            raise ValueError("truncated wasm section")
        sec = blob[pos:sec_end]
        pos = sec_end

        if sec_id == 1:
            count, sp = _read_uleb(sec, 0)
            for _ in range(count):
                if sec[sp] != 0x60:
                    raise ValueError("bad functype tag")
                sp += 1
                np_, sp = _read_uleb(sec, sp)
                params = list(sec[sp : sp + np_])
                sp += np_
                nr, sp = _read_uleb(sec, sp)
                results = list(sec[sp : sp + nr])
                sp += nr
                types.append((params, results))
        elif sec_id == 2:
            imp_count, _ = _read_uleb(sec, 0)
            if imp_count != 0:
                raise ValueError(f"forbidden wasm imports: {imp_count}")
        elif sec_id == 3:
            count, sp = _read_uleb(sec, 0)
            for _ in range(count):
                ti, sp = _read_uleb(sec, sp)
                func_types.append(ti)
        elif sec_id == 5:
            count, sp = _read_uleb(sec, 0)
            for _ in range(count):
                flags = sec[sp]
                sp += 1
                min_p, sp = _read_uleb(sec, sp)
                max_p: int | None = None
                if flags == 0x01:
                    max_p, sp = _read_uleb(sec, sp)
                elif flags != 0x00:
                    raise ValueError(f"unsupported memory limits flag 0x{flags:02x}")
                memories.append((min_p, max_p))
        elif sec_id == 8:
            raise ValueError("forbidden wasm start section")
        elif sec_id == 7:
            count, sp = _read_uleb(sec, 0)
            for _ in range(count):
                nlen, sp = _read_uleb(sec, sp)
                name = sec[sp : sp + nlen].decode("utf-8")
                sp += nlen
                kind = sec[sp]
                sp += 1
                idx, sp = _read_uleb(sec, sp)
                exports[name] = (kind, idx)
        elif sec_id == 10:
            count, sp = _read_uleb(sec, 0)
            for _ in range(count):
                blen, sp = _read_uleb(sec, sp)
                code_bodies.append(sec[sp : sp + blen])
                sp += blen

    allow_tiles = bool(opt_features & FEAT_VIEWPORT_TILES)
    allow_streams = bool(opt_features & FEAT_STREAMS)
    expected_count = 6 + (1 if allow_tiles else 0) + (2 if allow_streams else 0)
    if len(exports) != expected_count:
        raise ValueError(f"expected {expected_count} exports, got {len(exports)}")

    for req_name, req_kind in REQUIRED_WASM_EXPORTS.items():
        if req_name not in exports or exports[req_name][0] != req_kind:
            raise ValueError(f"missing required export {req_name}")
    mem_idx = exports["memory"][1]
    if mem_idx >= len(memories):
        raise ValueError("exported memory index out of range")
    min_p, max_p = memories[mem_idx]
    if max_p is None:
        raise ValueError("v0.4 memory must declare explicit max_pages")
    if max_p == 0 or max_p < min_p:
        raise ValueError(f"invalid memory limits min={min_p} max={max_p}")

    def check_sig(name: str, nparams: int, nresults: int) -> None:
        if name not in exports or exports[name][0] != 0x00:
            raise ValueError(f"missing func export {name}")
        params, results = types[func_types[exports[name][1]]]
        if params != [0x7F] * nparams or results != [0x7F] * nresults:
            raise ValueError(f"wrong signature for {name}")

    check_sig("sh_abi_version", 0, 1)
    check_sig("sh_alloc", 1, 1)
    check_sig("sh_free", 2, 0)
    check_sig("sh_dispatch", 6, 1)
    check_sig("sh_close", 1, 1)

    if allow_tiles:
        check_sig("sh_render_tile", 7, 1)
    elif "sh_render_tile" in exports:
        raise ValueError("unexpected sh_render_tile export")

    if allow_streams:
        check_sig("sh_stream_commit", 8, 1)
        check_sig("sh_stream_export", 5, 1)
    elif "sh_stream_commit" in exports or "sh_stream_export" in exports:
        raise ValueError("unexpected stream export")

    abi_fn_idx = exports["sh_abi_version"][1]
    body = code_bodies[abi_fn_idx]
    if len(body) < 4 or body[0] != 0x00 or body[1] != 0x41 or body[-1] != 0x0B:
        raise ValueError("unexpected sh_abi_version body")
    abi_val, _ = _read_sleb(body, 2)
    if abi_val != 0x00010000:
        raise ValueError(f"unsupported module abi version {abi_val}")
    return {"exports": sorted(exports.keys()), "abi_version": abi_val, "max_pages": max_p}


PUB_ID_RE = re.compile(r"^[a-zA-Z0-9._-]{1,64}$")


def parse_shsg_v1(blob: bytes) -> dict:
    if len(blob) < 83 or len(blob) > 225:
        raise ValueError(f"bad SHSG length: {len(blob)}")
    magic, ver, alg, pub_id_len, pk_len, sig_len, reserved = struct.unpack_from(">4sHHHHHH", blob, 0)
    if magic != b"SHSG" or ver != 1 or alg != 1 or reserved != 0:
        raise ValueError("bad SHSG header")
    if not (1 <= pub_id_len <= 64) or pk_len != 65 or not (1 <= sig_len <= 80):
        raise ValueError("bad SHSG field lengths")
    if 16 + pub_id_len + pk_len + sig_len != len(blob):
        raise ValueError("SHSG length mismatch or trailing bytes")
    pub_id = blob[16 : 16 + pub_id_len].decode("ascii")
    if not PUB_ID_RE.match(pub_id):
        raise ValueError("invalid SHSG publisher_id")
    pubkey = blob[16 + pub_id_len : 16 + pub_id_len + pk_len]
    if pubkey[0] != 0x04:
        raise ValueError("pubkey must be uncompressed X9.63")
    return {"publisher_id": pub_id, "pubkey_sha256": sha256_hex(pubkey), "sig_len": sig_len}


class TestHybridContractsV10(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.snapshot = json.loads(SNAPSHOT_PATH.read_text(encoding="utf-8"))

    def test_snapshot_digest_and_file_integrity(self) -> None:
        for rec in self.snapshot["documents"]:
            raw = (REPO_ROOT / rec["path"]).read_bytes()
            self.assertEqual(len(raw), rec["bytes"], rec["path"])
            self.assertEqual(sha256_hex(raw), rec["sha256"], rec["path"])

        for rec in self.snapshot["fixtures"]:
            raw = (FIXTURES_DIR / rec["path"]).read_bytes()
            self.assertEqual(len(raw), rec["bytes"], rec["path"])
            self.assertEqual(sha256_hex(raw), rec["sha256"], rec["path"])

        body = {
            k: self.snapshot[k]
            for k in ("schema", "contracts", "pinned_constants", "documents", "fixtures")
        }
        expected = sha256_hex(json.dumps(body, sort_keys=True, separators=(",", ":")).encode("utf-8"))
        self.assertEqual(self.snapshot["snapshot_sha256"], expected)

        for rec in self.snapshot["documents"]:
            text = (REPO_ROOT / rec["path"]).read_text(encoding="utf-8")
            self.assertNotIn("\u2014", text, rec["path"])
            self.assertNotIn("&mdash;", text, rec["path"])
            self.assertNotIn("&#8212;", text, rec["path"])

    def test_package_fixtures(self) -> None:
        pkg_dir = FIXTURES_DIR / "package"
        man = parse_manifest((pkg_dir / "manifest_valid.bin").read_bytes())
        self.assertEqual(man["package_id"], "com.example.mockapp")
        self.assertEqual(man["pef_length"], 21)
        self.assertEqual(man["payload_offset"], 24)
        man_s = parse_manifest((pkg_dir / "manifest_valid_streams.bin").read_bytes())
        self.assertEqual(man_s["optional_features"], FEAT_STREAMS)

        self.assertEqual(parse_cfrg0((pkg_dir / "cfrg_valid.bin").read_bytes()), 21)
        with self.assertRaisesRegex(ValueError, "kWholeFork"):
            parse_cfrg0((pkg_dir / "cfrg_kwholefork_invalid.bin").read_bytes())

        _ftype, df, rf = parse_macbinary_ii((pkg_dir / "pkg_valid_macbinary.bin").read_bytes())
        self.assertEqual(df, (pkg_dir / "pkg_valid_data_fork.bin").read_bytes())
        verified = verify_package_forks(df, rf)
        self.assertEqual(verified["canonical_digest"], man["canonical_digest"])

        for bad_name in (
            "manifest_bad_magic.bin",
            "manifest_unsupported_version.bin",
            "manifest_v04_rejected.bin",
            "manifest_unknown_opt_feature.bin",
            "manifest_bad_header_len.bin",
            "manifest_truncated.bin",
            "manifest_bad_package_id.bin",
        ):
            with self.assertRaises(ValueError, msg=bad_name):
                parse_manifest((pkg_dir / bad_name).read_bytes())

        shsg = parse_shsg_v1((pkg_dir / "shsg_valid_framing.bin").read_bytes())
        self.assertEqual(shsg["publisher_id"], "org.example.Publisher_1")
        for bad_shsg in (
            "shsg_bad_magic.bin",
            "shsg_bad_reserved.bin",
            "shsg_bad_pubkey_prefix.bin",
            "shsg_trailing_bytes.bin",
            "shsg_bad_publisher_id.bin",
        ):
            with self.assertRaises(ValueError, msg=bad_shsg):
                parse_shsg_v1((pkg_dir / bad_shsg).read_bytes())

    def test_wire_fixtures(self) -> None:
        wdir = FIXTURES_DIR / "wire"
        for good_name, expected_op in (
            ("hello_valid.bin", 0x0001),
            ("open_begin_valid.bin", 0x0002),
            ("open_chunk_valid.bin", 0x0003),
            ("open_commit_valid.bin", 0x0004),
            ("submit_valid.bin", 0x0005),
            ("poll_valid.bin", 0x0006),
            ("stream_begin_valid.bin", 0x0007),
            ("stream_begin_download_valid.bin", 0x0007),
            ("stream_chunk_valid.bin", 0x0008),
            ("stream_chunk_download_credit_valid.bin", 0x0008),
            ("stream_commit_valid.bin", 0x0009),
            ("stream_commit_download_valid.bin", 0x0009),
            ("viewport_open_valid.bin", 0x000A),
            ("tile_ack_valid.bin", 0x000B),
            ("cancel_valid.bin", 0x000C),
            ("close_valid.bin", 0x000D),
            ("render_tile_valid.bin", 0x000E),
        ):
            parsed = parse_wire_frame((wdir / good_name).read_bytes(), current_epoch=1)
            self.assertEqual(parsed["op"], expected_op, good_name)

        for bad_name in (
            "bad_prefix.bin",
            "truncated.bin",
            "unsupported_version.bin",
            "unsupported_v04_version.bin",
            "length_mismatch.bin",
            "unknown_op.bin",
            "stale_epoch.bin",
            "open_begin_bad_manifest_len.bin",
            "open_chunk_overflow.bin",
            "stream_begin_meta_overflow.bin",
            "stream_begin_download_nonzero_total.bin",
            "stream_chunk_download_bad_credit.bin",
            "stream_chunk_download_nonzero_buf.bin",
            "poll_out_cap_overflow.bin",
            "viewport_bad_tile_size.bin",
            "render_tile_bad_width_zero.bin",
            "render_tile_bad_width_over.bin",
            "render_tile_bad_height_over.bin",
        ):
            with self.assertRaises(ValueError, msg=bad_name):
                parse_wire_frame((wdir / bad_name).read_bytes(), current_epoch=1)

    def test_module_abi_fixtures(self) -> None:
        mdir = FIXTURES_DIR / "module"
        for fname, feat, count in (
            ("valid_feat0_core.wasm", 0, 6),
            ("valid_feat1_tiles.wasm", 1, 7),
            ("valid_feat2_streams.wasm", 2, 8),
            ("valid_feat3_tiles_streams.wasm", 3, 9),
        ):
            res = validate_wasm_module((mdir / fname).read_bytes(), opt_features=feat)
            self.assertEqual(res["abi_version"], 0x00010000, fname)
            self.assertEqual(len(res["exports"]), count, fname)

        for bad_name, feat in (
            ("invalid_unbounded_memory.wasm", 0),
            ("invalid_max_lt_min_memory.wasm", 0),
            ("invalid_has_import.wasm", 0),
            ("invalid_has_start.wasm", 0),
            ("invalid_missing_export.wasm", 0),
            ("invalid_missing_memory.wasm", 0),
            ("invalid_missing_stream_export.wasm", 2),
            ("invalid_wrong_stream_commit_sig.wasm", 2),
            ("invalid_wrong_stream_export_sig.wasm", 2),
            ("invalid_wrong_abi_version_v04.wasm", 0),
            ("invalid_bad_magic.wasm", 0),
        ):
            with self.assertRaises(ValueError, msg=bad_name):
                validate_wasm_module((mdir / bad_name).read_bytes(), opt_features=feat)

    def test_abi_header_and_docs_match_snapshot_constants(self) -> None:
        hdr = (REPO_ROOT / "SheepShaver/src/include/hybrid_abi.h").read_text(encoding="utf-8")
        broker_hdr = (REPO_ROOT / "SheepShaver/src/include/hybrid_broker.h").read_text(encoding="utf-8")
        self.assertIn("0x53684862u", hdr)
        self.assertIn("0x53684863u", hdr)
        self.assertIn("0x5368486Bu", hdr)
        self.assertIn("0x4879496Du", hdr)
        self.assertIn('"[SHEEP-HYBRID]"', hdr)
        self.assertIn("32768u", hdr)
        self.assertIn("4096u", hdr)
        self.assertIn("262144u", hdr)
        self.assertIn("220u", hdr)
        self.assertIn("0x00010000u", hdr)
        self.assertIn("HYBRID_FEAT_STREAMS", hdr)
        self.assertIn("NS_HYBRID_WASM_EXPORT_STREAM_COMMIT", hdr)
        self.assertIn("NS_HYBRID_WASM_EXPORT_STREAM_EXPORT", hdr)
        self.assertIn("NS_HYBRID_SIG_MAGIC", hdr)
        self.assertIn("kHybridMaxStreamMetaBytes", broker_hdr)
        self.assertIn("NS_HYBRID_MAX_STREAM_META_BYTES", broker_hdr)
        gp_doc = (REPO_ROOT / "docs/hybrid/contracts/v1.0/guest-protocol.md").read_text(encoding="utf-8")
        expected_shhk = f"0x{0x53480100 ^ 0x4859000F ^ 0x53684862:08X}"
        self.assertEqual(expected_shhk, "0x4879496D")
        self.assertIn(expected_shhk, gp_doc)
        self.assertIn("0x53480100", gp_doc)
        self.assertIn("0x4859000F", gp_doc)
        self.assertIn("4096", gp_doc)


if __name__ == "__main__":
    unittest.main()
