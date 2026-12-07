"""Build the PCI-interrupt research PEF from the pinned guest driver and irq.s."""

import argparse
import hashlib
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile

here = Path(__file__).resolve().parent
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("output", type=Path)
args = parser.parse_args()
pef = bytearray((here.parents[1] / "src/EthernetDriver/ethernet.ndrv").read_bytes())
if (
    hashlib.sha256(pef).hexdigest()
    != "2f785f7e73a92c25b01ca2a0e403c99bf103d0abbaff48dcc1d416cebbc0f144"
):
    raise ValueError("driver changed, rederive offsets and calling convention")


def llvm(name):
    return shutil.which(name) or str(Path("/opt/homebrew/opt/llvm/bin") / name)


with tempfile.TemporaryDirectory() as work:
    obj = Path(work) / "irq.o"
    raw = Path(work) / "irq.bin"
    subprocess.run(
        [
            llvm("llvm-mc"),
            "-triple=powerpc",
            "-filetype=obj",
            str(here / "irq.s"),
            "-o",
            obj,
        ],
        check=True,
    )
    relocs = subprocess.check_output(
        [llvm("llvm-readobj"), "--relocations", obj], text=True
    )
    if "R_PPC" in relocs:
        raise ValueError("unexpected unresolved assembly relocation")
    subprocess.run(
        [llvm("llvm-objcopy"), "-O", "binary", "--only-section=.text", obj, raw],
        check=True,
    )
    overlay = raw.read_bytes()
for offset, selector in [
    (0x2E0, 4),
    (0x330, 5),
    (0x380, 6),
    (0x3D0, 7),
    (0x224, 45),
    (0x234, 45),
    (0x740, 46),
]:
    struct.pack_into(">I", pef, offset, 0x18001002 | (selector << 6))
for offset in (0x240, 0x290, 0x700):
    pef[offset : offset + 4] = overlay[offset : offset + 4]
pef[10960:10960] = overlay[10960:]
for offset in (48, 52, 56):
    struct.pack_into(">I", pef, offset, len(overlay) - 544)
struct.pack_into(">I", pef, 76, 0x3000)  # zero-fill the IRQ state and RX buffer
struct.pack_into(">I", pef, 88, len(overlay))
args.output.write_bytes(pef)
print(f"{len(pef)} bytes, SHA-256 {hashlib.sha256(pef).hexdigest()}")
