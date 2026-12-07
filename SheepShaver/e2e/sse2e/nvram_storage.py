"""Independent, read-only native Store witness for stopped test artifacts.

Coordinates come from nvram_image.cpp, nvram_firmware_transaction.cpp and the
v02.28 APL/XPRAM contract. This is not a creator, repair or admission authority.
"""
from __future__ import annotations

import hashlib
import os
import re
import stat
import struct
import zlib
from pathlib import Path

CONTEXT = "6b50f4c4631bf4394a8c120c27dc65fb290f6ccb1d46fc7dc721973dbed10571"
HEADER = 128
CONTEXT_BYTES = 64
BANK_BYTES = 8192
STORE_BYTES = HEADER + CONTEXT_BYTES + 2 * BANK_BYTES


def sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def file_sha(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def checksum(header: bytes) -> int:
    total = 0
    for i, byte in enumerate(header):
        if i != 1:
            total += byte
            total = (total & 255) + (total >> 8)
    return total


def decode(raw: bytes, identity: str) -> dict:
    """Validate envelope and independently select unsigned newer bank (A on tie).

    Inner partition failures are separate from outer bank validity, matching
    the engine. A readable selected APL field is a storage witness, never proof
    that this field was the guest's winning startup persistence source.
    """
    if not re.fullmatch("[0-9a-f]{32}", identity):
        raise ValueError("invalid bound device identity")
    if len(raw) != STORE_BYTES or raw[:8] != b"NSNVRAM1":
        raise ValueError("invalid native Store shape")
    if struct.unpack(">IIII", raw[8:24]) != (1, HEADER, 2, STORE_BYTES - HEADER):
        raise ValueError("unsupported native Store envelope")
    generation = int.from_bytes(raw[24:32], "big")
    if not generation or raw[32:64] != identity.encode("ascii"):
        raise ValueError("Store generation or identity mismatch")
    if sha(raw[:64] + bytes(64) + raw[128:]).encode("ascii") != raw[64:128]:
        raise ValueError("Store envelope digest mismatch")
    if raw[128:192] != CONTEXT.encode("ascii"):
        raise ValueError("Store context policy mismatch")
    banks = []
    for index in (0, 1):
        bank = raw[192 + index * BANK_BYTES:192 + (index + 1) * BANK_BYTES]
        guest_generation = int.from_bytes(bank[20:24], "big")
        valid = (bank[0] == 0x5a and bank[1] == checksum(bank[:16])
                 and int.from_bytes(bank[16:20], "big") == zlib.adler32(bank[20:])
                 and guest_generation != 0)
        banks.append({"bank": index, "generation": guest_generation, "valid": valid,
                      "sha256": sha(bank)})
    candidates = [b for b in banks if b["valid"]]
    selected = max(candidates, key=lambda b: b["generation"]) if candidates else None
    result = {"sha256": sha(raw), "identity": identity, "host_generation": generation,
              "banks": banks, "selected_bank": selected["bank"] if selected else None,
              "selected_guest_generation": selected["generation"] if selected else None,
              "hiliteRGB": None, "partition_error": None}
    if selected:
        base = 192 + selected["bank"] * BANK_BYTES
        bank = raw[base:base + BANK_BYTES]
        at, apl = 0, []
        while at < BANK_BYTES:
            header = bank[at:at + 16]
            size = int.from_bytes(header[2:4], "big") * 16
            if (len(header) != 16 or size < 16 or at + size > BANK_BYTES
                    or checksum(header) != header[1]):
                result["partition_error"] = f"invalid partition at {at:#x}"
                break
            if header[0] == 0xa0 and header[4:16].rstrip(b"\0") == b"APL,MacOS75":
                if size < 16 + 256:
                    result["partition_error"] = "short APL XPRAM partition"
                    break
                apl.append((at + 16, bank[at + 16 + 0x82:at + 16 + 0x88].hex()))
            at += size
        if not result["partition_error"]:
            if len(apl) == 1:
                result.update(apl_payload_offset=apl[0][0], hiliteRGB=apl[0][1])
            else:
                result["partition_error"] = "selected bank needs exactly one APL partition"
    return result


def inspect(path: Path, identity: str) -> dict:
    fd = os.open(path, os.O_RDONLY | os.O_CLOEXEC | os.O_NOFOLLOW | os.O_NONBLOCK)
    with os.fdopen(fd, "rb") as stream:
        metadata = os.fstat(stream.fileno())
        if not stat.S_ISREG(metadata.st_mode) or metadata.st_nlink != 1 or metadata.st_size != STORE_BYTES:
            raise ValueError("native Store witness needs one bounded regular file")
        raw = stream.read(STORE_BYTES + 1)
    return decode(raw, identity)


def corrupt_for_test(raw: bytes, identity: str, fault: str) -> bytes:
    """Bounded fault injection into an OWNED stopped test copy, never a remedy.

    Require an independently valid input. Only bank-checksum injections repair
    the outer hash: otherwise the test would exercise host corruption instead
    of the intended guest-bank validity boundary.
    """
    before = decode(raw, identity)
    if before["selected_bank"] is None:
        raise ValueError("fault input has no valid bank")
    data = bytearray(raw)
    if fault in ("one-bank", "both-banks"):
        targets = [before["selected_bank"]] if fault == "one-bank" else [0, 1]
        for bank in targets:
            data[192 + bank * BANK_BYTES + 1] ^= 1
        data[64:128] = bytes(64)
        data[64:128] = sha(data).encode("ascii")
    elif fault == "host-corruption":
        data[-1] ^= 1
    else:
        raise ValueError("unknown native Store fault")
    return bytes(data)
