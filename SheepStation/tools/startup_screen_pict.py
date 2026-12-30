#!/usr/bin/env python3
"""Clean-room Classic Mac OS 9 StartupScreen ('PICT' ID 0) generator.

Encodes a 640x480 PNG (or RGB/RGBA image) into a PackBits-compressed PICT v2
resource (opcode 0x009A DirectBitsRect, packType=4, 32-bit ARGB component
planes, even-byte word alignment before 0x00FF EndOfPicture) and wraps it in
a Classic Mac OS Resource Manager fork with resource 'PICT' ID 0.

Contains zero Apple bytes or ROM code.
"""

from __future__ import annotations

import argparse
import hashlib
import os
import shutil
import struct
import subprocess
import tempfile
from pathlib import Path
from typing import Sequence

from PIL import Image

TARGET_WIDTH = 640
TARGET_HEIGHT = 480
DEFAULT_ASSET_REL = Path("SheepStation/assets/os93-beta1-startup-screen.png")

# Deterministic fixed Mac epoch timestamp (seconds since 1904-01-01) for
# reproducible MacBinary II archives.
DETERMINISTIC_MAC_EPOCH = 3_880_448_104

PICT_OP_CLIP_RGN = 0x0001
PICT_OP_VERSION_OP = 0x0011
PICT_OP_DEF_HILITE = 0x001E
PICT_OP_DIRECT_BITS_RECT = 0x009A
PICT_OP_DIRECT_BITS_RGN = 0x009B
PICT_OP_END_OF_PICTURE = 0x00FF
PICT_OP_VERSION_2 = 0x02FF
PICT_OP_HEADER_OP = 0x0C00


def packbits_compress(row: bytes) -> bytes:
    """Compress one scanline using standard Apple PackBits RLE.

    Never emits the -128 (0x80) no-op control byte.
    """
    n = len(row)
    out = bytearray()
    i = 0
    lit_start = 0

    def flush_literals(end: int) -> None:
        nonlocal lit_start
        while lit_start < end:
            chunk = min(128, end - lit_start)
            out.append(chunk - 1)
            out.extend(row[lit_start : lit_start + chunk])
            lit_start += chunk

    while i < n:
        # Count identical bytes starting at i (capped at 128).
        run_len = 1
        while i + run_len < n and run_len < 128 and row[i + run_len] == row[i]:
            run_len += 1

        # Emit a repeat run for 3+ identical bytes, or 2 identical bytes when no
        # pending literal run precedes them (saves 1 byte vs 2-byte literal).
        if run_len >= 3 or (run_len == 2 and lit_start == i):
            flush_literals(i)
            out.append((257 - run_len) & 0xFF)
            out.append(row[i])
            i += run_len
            lit_start = i
        else:
            i += 1
            if i - lit_start == 128:
                flush_literals(i)

    flush_literals(n)
    return bytes(out)


def packbits_decompress(encoded: bytes, expected_len: int) -> bytes:
    """Decompress a single PackBits-encoded scanline and verify exact length."""
    out = bytearray()
    pos = 0
    while pos < len(encoded):
        flag = struct.unpack_from(">b", encoded, pos)[0]
        pos += 1
        if flag >= 0:
            count = flag + 1
            if pos + count > len(encoded):
                raise ValueError("PackBits literal run extends past scanline end")
            out.extend(encoded[pos : pos + count])
            pos += count
        elif flag != -128:
            count = 1 - flag
            if pos >= len(encoded):
                raise ValueError("PackBits repeat run missing byte")
            out.extend(bytes([encoded[pos]]) * count)
            pos += 1
        # flag == -128 is a PackBits no-op
    if len(out) != expected_len:
        raise ValueError(
            f"PackBits scanline unpacked to {len(out)} bytes, expected {expected_len}"
        )
    return bytes(out)


def encode_pict_v2_from_rgba(
    rgba: bytes,
    width: int = TARGET_WIDTH,
    height: int = TARGET_HEIGHT,
    *,
    opcode: int = PICT_OP_DIRECT_BITS_RECT,
) -> bytes:
    """Encode raw top-down RGBA bytes into a PICT v2 resource payload (no 512B file header)."""
    if width <= 0 or height <= 0 or width > 4095 or height > 4095:
        raise ValueError(f"unsupported PICT dimensions {width}x{height}")
    if len(rgba) != width * height * 4:
        raise ValueError(
            f"RGBA buffer length {len(rgba)} does not match {width}x{height}x4"
        )
    if opcode not in (PICT_OP_DIRECT_BITS_RECT, PICT_OP_DIRECT_BITS_RGN):
        raise ValueError(f"unsupported DirectBits opcode 0x{opcode:04x}")

    rect = struct.pack(">hhhh", 0, 0, height, width)
    clip_rgn = struct.pack(">H", 10) + rect
    fixed_rect = struct.pack(">iiii", 0, 0, width << 16, height << 16)

    out = bytearray()
    # picSize placeholder (filled at end with min(len, 0xFFFF)) + picFrame
    out.extend(b"\x00\x00")
    out.extend(rect)

    # VersionOp (0x0011) + PICT v2 (0x02FF)
    out.extend(struct.pack(">HH", PICT_OP_VERSION_OP, PICT_OP_VERSION_2))

    # HeaderOp (0x0C00): 0xFFFFFFFF (standard v2), fixed-point bounds, 0 reserved
    out.extend(struct.pack(">HI", PICT_OP_HEADER_OP, 0xFFFFFFFF))
    out.extend(fixed_rect)
    out.extend(struct.pack(">I", 0))

    # DefHilite (0x001E)
    out.extend(struct.pack(">H", PICT_OP_DEF_HILITE))

    # ClipRgn (0x0001)
    out.extend(struct.pack(">H", PICT_OP_CLIP_RGN))
    out.extend(clip_rgn)

    # DirectBitsRect (0x009A) or DirectBitsRgn (0x009B)
    uncompressed_row_bytes = width * 4
    row_bytes_field = uncompressed_row_bytes | 0x8000
    out.extend(struct.pack(">H", opcode))
    # PixMap (50 bytes):
    #   baseAddr (0x000000FF), rowBytes, bounds, pmVersion=0, packType=4, packSize=0,
    #   hRes=72dpi, vRes=72dpi, pixelType=16 (direct), pixelSize=32, cmpCount=4,
    #   cmpSize=8, planeBytes=0, pmTable=0, pmReserved=0
    out.extend(
        struct.pack(
            ">IH8sHHIiiHHHHIII",
            0x000000FF,
            row_bytes_field,
            rect,
            0,  # pmVersion
            4,  # packType = PackBits per component
            0,  # packSize
            0x00480000,  # hRes (72.0 fixed)
            0x00480000,  # vRes (72.0 fixed)
            16,  # pixelType (direct)
            32,  # pixelSize
            4,  # cmpCount (A, R, G, B)
            8,  # cmpSize
            0,  # planeBytes
            0,  # pmTable
            0,  # pmReserved
        )
    )
    # srcRect, dstRect, mode (0x0000 = srcCopy)
    out.extend(rect)
    out.extend(rect)
    out.extend(struct.pack(">H", 0x0000))
    if opcode == PICT_OP_DIRECT_BITS_RGN:
        out.extend(clip_rgn)

    # Scanlines: [A x width][R x width][G x width][B x width], PackBits-compressed
    use_two_byte_len = uncompressed_row_bytes > 250
    for y in range(height):
        row_slice = rgba[y * uncompressed_row_bytes : (y + 1) * uncompressed_row_bytes]
        r_plane = row_slice[0::4]
        g_plane = row_slice[1::4]
        b_plane = row_slice[2::4]
        a_plane = row_slice[3::4]
        planar_row = a_plane + r_plane + g_plane + b_plane
        compressed = packbits_compress(planar_row)
        if use_two_byte_len:
            out.extend(struct.pack(">H", len(compressed)))
        else:
            out.append(len(compressed))
        out.extend(compressed)

    # PICT v2 opcodes must sit on an even byte offset.
    if len(out) & 1:
        out.append(0x00)

    # EndOfPicture (0x00FF)
    out.extend(struct.pack(">H", PICT_OP_END_OF_PICTURE))

    struct.pack_into(">H", out, 0, min(len(out), 0xFFFF))
    return bytes(out)


def decode_pict_v2(pict_bytes: bytes) -> tuple[int, int, bytes]:
    """Decode a PICT v2 payload produced by encode_pict_v2_from_rgba into (width, height, rgba)."""
    if len(pict_bytes) < 12:
        raise ValueError("PICT v2 buffer too short")
    pic_size, top, left, bottom, right = struct.unpack_from(">Hhhhh", pict_bytes, 0)
    expected_pic_size = min(len(pict_bytes), 0xFFFF)
    if pic_size != expected_pic_size:
        raise ValueError(f"picSize 0x{pic_size:04x} != expected 0x{expected_pic_size:04x}")
    width = right - left
    height = bottom - top
    if width <= 0 or height <= 0:
        raise ValueError(f"invalid picFrame ({top}, {left}, {bottom}, {right})")

    pos = 10
    seen_direct_bits = False
    rgba_out = bytearray()

    while pos < len(pict_bytes):
        if pos & 1:
            raise ValueError(f"PICT v2 opcode at odd offset {pos}")
        (op,) = struct.unpack_from(">H", pict_bytes, pos)
        pos += 2
        if op == PICT_OP_VERSION_OP:
            (ver,) = struct.unpack_from(">H", pict_bytes, pos)
            pos += 2
            if ver != PICT_OP_VERSION_2:
                raise ValueError(f"unexpected PICT version 0x{ver:04x}")
        elif op == PICT_OP_HEADER_OP:
            if pos + 24 > len(pict_bytes):
                raise ValueError("truncated HeaderOp")
            pos += 24
        elif op == PICT_OP_DEF_HILITE:
            pass
        elif op == PICT_OP_CLIP_RGN:
            (rgn_size,) = struct.unpack_from(">H", pict_bytes, pos)
            if rgn_size < 10 or pos + rgn_size > len(pict_bytes):
                raise ValueError("invalid ClipRgn size")
            pos += rgn_size
        elif op in (PICT_OP_DIRECT_BITS_RECT, PICT_OP_DIRECT_BITS_RGN):
            if pos + 50 + 18 > len(pict_bytes):
                raise ValueError("truncated DirectBits header")
            (
                _base_addr,
                row_bytes_raw,
                _btop,
                _bleft,
                _bbottom,
                _bright,
                _pm_ver,
                pack_type,
                _pack_size,
                _hres,
                _vres,
                pixel_type,
                pixel_size,
                cmp_count,
                cmp_size,
                _plane_bytes,
                _pm_table,
                _pm_reserved,
            ) = struct.unpack_from(">IH4hHHIiiHHHHIII", pict_bytes, pos)
            pos += 50
            row_bytes = row_bytes_raw & 0x3FFF
            if (row_bytes_raw & 0x8000) == 0 or row_bytes != width * 4:
                raise ValueError(f"unexpected rowBytes 0x{row_bytes_raw:04x}")
            if (pack_type, pixel_type, pixel_size, cmp_count, cmp_size) != (4, 16, 32, 4, 8):
                raise ValueError(
                    f"unexpected PixMap format {(pack_type, pixel_type, pixel_size, cmp_count, cmp_size)}"
                )
            # srcRect (8) + dstRect (8) + mode (2)
            pos += 18
            if op == PICT_OP_DIRECT_BITS_RGN:
                (rgn_size,) = struct.unpack_from(">H", pict_bytes, pos)
                pos += rgn_size

            use_two_byte_len = row_bytes > 250
            rgba_out = bytearray(width * height * 4)
            for y in range(height):
                if use_two_byte_len:
                    (cmp_len,) = struct.unpack_from(">H", pict_bytes, pos)
                    pos += 2
                else:
                    cmp_len = pict_bytes[pos]
                    pos += 1
                if pos + cmp_len > len(pict_bytes):
                    raise ValueError(f"truncated scanline {y}")
                planar = packbits_decompress(pict_bytes[pos : pos + cmp_len], width * 4)
                pos += cmp_len
                a_plane = planar[0:width]
                r_plane = planar[width : width * 2]
                g_plane = planar[width * 2 : width * 3]
                b_plane = planar[width * 3 : width * 4]
                row_base = y * width * 4
                for x in range(width):
                    off = row_base + x * 4
                    rgba_out[off] = r_plane[x]
                    rgba_out[off + 1] = g_plane[x]
                    rgba_out[off + 2] = b_plane[x]
                    rgba_out[off + 3] = a_plane[x]

            if pos & 1:
                if pict_bytes[pos] != 0:
                    raise ValueError("non-zero word-alignment pad byte before EndOfPicture")
                pos += 1
            seen_direct_bits = True
        elif op == PICT_OP_END_OF_PICTURE:
            if pos != len(pict_bytes):
                raise ValueError(f"{len(pict_bytes) - pos} trailing bytes after EndOfPicture")
            if not seen_direct_bits:
                raise ValueError("EndOfPicture reached without DirectBits opcode")
            return width, height, bytes(rgba_out)
        else:
            raise ValueError(f"unexpected PICT v2 opcode 0x{op:04x}")

    raise ValueError("missing 0x00FF EndOfPicture opcode")


def load_image_rgba(
    image_path: Path,
    *,
    width: int = TARGET_WIDTH,
    height: int = TARGET_HEIGHT,
    allow_resize: bool = False,
) -> tuple[int, int, bytes]:
    """Load an image file as top-down 8-bit RGBA bytes with opaque alpha."""
    with Image.open(image_path) as im:
        if im.size != (width, height):
            if not allow_resize:
                raise ValueError(
                    f"{image_path} dimensions {im.size} != expected {(width, height)} "
                    "(pass allow_resize=True / --resize to resample)"
                )
            rgb = im.convert("RGB").resize((width, height), Image.Resampling.LANCZOS)
        else:
            rgb = im.convert("RGB")
        rgba_im = rgb.convert("RGBA")
        return width, height, rgba_im.tobytes()


def encode_pict_v2_from_image(
    image_path: Path,
    *,
    width: int = TARGET_WIDTH,
    height: int = TARGET_HEIGHT,
    allow_resize: bool = False,
    opcode: int = PICT_OP_DIRECT_BITS_RECT,
) -> bytes:
    """Encode an image file into a PICT v2 resource payload (without 512B file header)."""
    w, h, rgba = load_image_rgba(
        image_path, width=width, height=height, allow_resize=allow_resize
    )
    return encode_pict_v2_from_rgba(rgba, w, h, opcode=opcode)


def build_pict_resource_fork(pict_bytes: bytes, *, resource_id: int = 0) -> bytes:
    """Wrap PICT v2 bytes in a Classic Mac OS Resource Manager fork ('PICT' ID 0)."""
    if not -32768 <= resource_id <= 32767:
        raise ValueError(f"resource ID {resource_id} out of i16 range")
    data_off = 256
    data_area = struct.pack(">I", len(pict_bytes)) + pict_bytes
    data_len = len(data_area)
    map_off = data_off + data_len
    map_len = 50

    header = struct.pack(">IIII", data_off, map_off, data_len, map_len)
    rmap = bytearray(map_len)
    rmap[0:16] = header
    # bytes 16..24: nextMapHandle (4B), fileRef (2B), resAttrs (2B) = 0
    struct.pack_into(">HH", rmap, 24, 28, 50)  # type_list_off=28, name_list_off=50
    struct.pack_into(">H", rmap, 28, 0)  # num_types_minus_1 = 0 (1 type)
    struct.pack_into(">4sHH", rmap, 30, b"PICT", 0, 10)  # type='PICT', count-1=0, ref_off=10
    struct.pack_into(">hhII", rmap, 38, resource_id, -1, 0x00000000, 0)

    return header + bytes(240) + data_area + bytes(rmap)


def build_startup_screen_forks(
    image_path: Path,
    *,
    allow_resize: bool = False,
    opcode: int = PICT_OP_DIRECT_BITS_RECT,
) -> tuple[bytes, bytes]:
    """Return (data_fork, resource_fork) for Classic Mac OS 9 System Folder:StartupScreen."""
    pict_bytes = encode_pict_v2_from_image(
        image_path, allow_resize=allow_resize, opcode=opcode
    )
    resource_fork = build_pict_resource_fork(pict_bytes, resource_id=0)
    return b"", resource_fork


def _macbinary_crc16(header_124: bytes) -> int:
    crc = 0
    for byte in header_124:
        crc ^= byte << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return crc


def build_macbinary_ii(
    name: str,
    data_fork: bytes,
    resource_fork: bytes,
    *,
    file_type: bytes = b"PICT",
    creator: bytes = b"ttxt",
    fd_flags: int = 0x0000,
    mac_timestamp: int = DETERMINISTIC_MAC_EPOCH,
) -> bytes:
    """Wrap (data_fork, resource_fork) into a deterministic MacBinary II byte stream."""
    encoded_name = name.encode("mac_roman")
    if not (1 <= len(encoded_name) <= 63):
        raise ValueError(f"MacBinary II name {name!r} must be 1..63 MacRoman bytes")
    if len(file_type) != 4 or len(creator) != 4:
        raise ValueError("file_type and creator must be 4 bytes")

    hdr = bytearray(128)
    hdr[0] = 0  # old version
    hdr[1] = len(encoded_name)
    hdr[2 : 2 + len(encoded_name)] = encoded_name
    hdr[65:69] = file_type
    hdr[69:73] = creator
    hdr[73] = (fd_flags >> 8) & 0xFF
    struct.pack_into(">II", hdr, 83, len(data_fork), len(resource_fork))
    struct.pack_into(">II", hdr, 91, mac_timestamp, mac_timestamp)
    hdr[101] = fd_flags & 0xFF
    hdr[122] = 129  # MacBinary II version
    hdr[123] = 129  # minimum version needed
    struct.pack_into(">H", hdr, 124, _macbinary_crc16(bytes(hdr[:124])))

    def pad128(blob: bytes) -> bytes:
        rem = len(blob) % 128
        return blob if rem == 0 else blob + bytes(128 - rem)

    return bytes(hdr) + pad128(data_fork) + pad128(resource_fork)


def build_startup_screen_payload(
    image_path: Path,
    *,
    allow_resize: bool = False,
    opcode: int = PICT_OP_DIRECT_BITS_RECT,
) -> dict[str, object]:
    """Return forks, Finder metadata, and SHA-256 digests for StartupScreen."""
    data_fork, resource_fork = build_startup_screen_forks(
        image_path, allow_resize=allow_resize, opcode=opcode
    )
    return {
        "name": "StartupScreen",
        "install_path": "/System Folder/StartupScreen",
        "file_type": "PICT",
        "creator": "ttxt",
        "fd_flags": 0,
        "data_fork": data_fork,
        "resource_fork": resource_fork,
        "data_fork_bytes": len(data_fork),
        "resource_fork_bytes": len(resource_fork),
        "data_fork_sha256": hashlib.sha256(data_fork).hexdigest(),
        "resource_fork_sha256": hashlib.sha256(resource_fork).hexdigest(),
    }


def write_resource_fork(
    output_path: Path,
    image_path: Path,
    *,
    allow_resize: bool = False,
    opcode: int = PICT_OP_DIRECT_BITS_RECT,
) -> bytes:
    """Build and write the raw StartupScreen resource fork to output_path."""
    _, rsrc = build_startup_screen_forks(
        image_path, allow_resize=allow_resize, opcode=opcode
    )
    output_path.parent.mkdir(parents=True, exist_ok=True)
    output_path.write_bytes(rsrc)
    return rsrc


def write_macbinary(
    output_path: Path,
    image_path: Path,
    *,
    name: str = "StartupScreen",
    file_type: bytes = b"PICT",
    creator: bytes = b"ttxt",
    fd_flags: int = 0x0000,
    allow_resize: bool = False,
    opcode: int = PICT_OP_DIRECT_BITS_RECT,
) -> bytes:
    """Build and write a MacBinary II StartupScreen archive to output_path."""
    df, rf = build_startup_screen_forks(
        image_path, allow_resize=allow_resize, opcode=opcode
    )
    mb = build_macbinary_ii(
        name, df, rf, file_type=file_type, creator=creator, fd_flags=fd_flags
    )
    output_path.parent.mkdir(parents=True, exist_ok=True)
    output_path.write_bytes(mb)
    return mb


def install_startup_screen_hfs_image(
    hfs_image: Path,
    image_path: Path,
    *,
    dest_hfs_path: str = ":StartupScreen",
    partition: int = 0,
    allow_resize: bool = False,
    opcode: int = PICT_OP_DIRECT_BITS_RECT,
) -> None:
    """Copy a MacBinary II StartupScreen onto an unmounted classic HFS image via hfsutils.

    Uses a temporary HOME directory so user ~/.hcwd is never modified.
    """
    for tool in ("hmount", "hcopy", "humount"):
        if shutil.which(tool) is None:
            raise RuntimeError(f"missing required hfsutils binary {tool!r}")

    with tempfile.TemporaryDirectory(prefix="ss-pict-hfs-") as tmp:
        tmp_path = Path(tmp)
        mb_path = tmp_path / "StartupScreen.bin"
        write_macbinary(
            mb_path, image_path, allow_resize=allow_resize, opcode=opcode
        )
        env = dict(os.environ, HOME=str(tmp_path))
        subprocess.run(
            ["hmount", str(hfs_image), str(partition)],
            env=env,
            check=True,
            capture_output=True,
            text=True,
        )
        try:
            subprocess.run(
                ["hcopy", "-m", str(mb_path), dest_hfs_path],
                env=env,
                check=True,
                capture_output=True,
                text=True,
            )
        finally:
            subprocess.run(
                ["humount"],
                env=env,
                check=False,
                capture_output=True,
                text=True,
            )


def _default_input_path() -> Path:
    repo_root = Path(__file__).resolve().parents[2]
    return repo_root / DEFAULT_ASSET_REL


def main(argv: Sequence[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Build Classic Mac OS 9 StartupScreen ('PICT' ID 0) forks from a 640x480 image."
    )
    parser.add_argument(
        "--input",
        type=Path,
        default=_default_input_path(),
        help=f"Input PNG/image path (default: {DEFAULT_ASSET_REL})",
    )
    parser.add_argument(
        "--output-rsrc",
        type=Path,
        help="Write raw Resource Manager fork bytes here",
    )
    parser.add_argument(
        "--output-bin",
        type=Path,
        help="Write MacBinary II (.bin) StartupScreen file here",
    )
    parser.add_argument(
        "--output-pict",
        type=Path,
        help="Write standalone .pict file (with 512-byte zero header) here",
    )
    parser.add_argument(
        "--hfs-image",
        type=Path,
        help="Install MacBinary StartupScreen onto an unmounted classic HFS test image via hfsutils",
    )
    parser.add_argument(
        "--hfs-dest",
        default=":StartupScreen",
        help="Destination path on --hfs-image (default: :StartupScreen)",
    )
    parser.add_argument(
        "--hfs-partition",
        type=int,
        default=0,
        help="Partition number for hmount (default: 0)",
    )
    parser.add_argument(
        "--resize",
        action="store_true",
        help="Resize input image to 640x480 with Lanczos if dimensions differ",
    )
    parser.add_argument(
        "--opcode",
        choices=("0x009A", "0x009B"),
        default="0x009A",
        help="PICT v2 DirectBits opcode (default: 0x009A DirectBitsRect)",
    )
    args = parser.parse_args(argv)

    opcode = PICT_OP_DIRECT_BITS_RECT if args.opcode == "0x009A" else PICT_OP_DIRECT_BITS_RGN

    if not args.output_rsrc and not args.output_bin and not args.output_pict and not args.hfs_image:
        parser.error("specify at least one of --output-rsrc, --output-bin, --output-pict, or --hfs-image")

    if args.output_pict:
        pict = encode_pict_v2_from_image(
            args.input, allow_resize=args.resize, opcode=opcode
        )
        args.output_pict.parent.mkdir(parents=True, exist_ok=True)
        args.output_pict.write_bytes(bytes(512) + pict)
        print(f"Wrote standalone PICT ({512 + len(pict)} bytes) to {args.output_pict}")

    if args.output_rsrc:
        rsrc = write_resource_fork(
            args.output_rsrc, args.input, allow_resize=args.resize, opcode=opcode
        )
        print(
            f"Wrote resource fork ({len(rsrc)} bytes, sha256={hashlib.sha256(rsrc).hexdigest()}) "
            f"to {args.output_rsrc}"
        )

    if args.output_bin:
        mb = write_macbinary(
            args.output_bin, args.input, allow_resize=args.resize, opcode=opcode
        )
        print(
            f"Wrote MacBinary II ({len(mb)} bytes, sha256={hashlib.sha256(mb).hexdigest()}) "
            f"to {args.output_bin}"
        )

    if args.hfs_image:
        install_startup_screen_hfs_image(
            args.hfs_image,
            args.input,
            dest_hfs_path=args.hfs_dest,
            partition=args.hfs_partition,
            allow_resize=args.resize,
            opcode=opcode,
        )
        print(f"Installed StartupScreen to {args.hfs_image} ({args.hfs_dest})")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
