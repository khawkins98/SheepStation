#!/usr/bin/env python3
"""addr.py — SheepShaver/NewSheep address-space converter + range classifier.

The recurring bug class (cost us 5× during S1): applying a base to an offset/address
WITHOUT confirming which space it's in — e.g. treating a ROM-dump offset 0x36e8c0 as a
physical address when 0x50000000+0x36e8c0 = ROM addr 0x5036e8c0; or a RAMBase=0 slip.
The *byte/value* looks verified; the *space+base assumption* is what's wrong.

This tool FORCES you to name the source space (--from is required), then prints the value
in every space + classifies its range. If it had existed:
    addr.py 0x36e8c0 --from dumpfile:rom_decompressed.bin
would have printed "ROM addr 0x50314700... this is a ROM offset, NOT a physical address."

Canonical map (see docs/dev/AGENT-CONTEXT.md "Address spaces"):
  ROMBase   0x50000000          ROM image/aperture; dump offset N -> ROM addr 0x50000000+N (NOT phys)
  RAM_BASE  0x10000000  size 0x10000000  -> mainRAM [0x10000000, 0x20000000)  (NOT based at 0)
  lowmem    [0, 0x10000000)      NK staging (~0x00c00000 ROM copy, NK body ~0x00f00000), exc vectors
  NATMEM    0x400000000000       host = guest-phys + NATMEM
  DBAT/SR windows (e.g. 0x68000000 -> phys 0x00f00000) are guest VIRTUAL — translate, don't offset.
Sibling tool: tools/kdp-layout.py — given SDR1/SPRG0/KDP, prints named NanoKernel KDP/ECB
cell addresses (avoids the HTAB-vs-KDP 0x2000 base error). This tool does address-SPACE conversion.
"""
import argparse, sys

ROM_BASE   = 0x50000000
ROM_SIZE   = 0x00500000          # ROM_AREA_SIZE: [0x50000000, 0x50500000)
# The decoded ROM *image* is only 4 MB; the area's last 1 MB is patch/mirror space that no ROM
# dump contains, and the sealed-ROM realm in vm_instruction_realm.cpp stops there too. Quoting a
# "ROM offset" above this is the offset-vs-space error this tool exists to prevent (#1358).
ROM_IMAGE_SIZE = 0x00400000      # [0x50000000, 0x50400000) — matches dumps/rom901*.bin (4 MB)
# Above the ROM area sit two SheepShaver fabrications that are NOT ROM despite the 0x50 prefix
# (main_unix.cpp: SheepMem::Init acquires at ROM_BASE + ROM_AREA_SIZE + SIG_STACK_SIZE).
# A PC in here is our own generated thunk or shared data, so no ROM disassembly can explain it —
# #1358 lost time to 0x5058ffc8 being read as a ROM address for months.
SIG_STACK_BASE = ROM_BASE + ROM_SIZE            # 0x50500000, SIG_STACK_SIZE = 64 KB
SHEEPMEM_BASE  = SIG_STACK_BASE + 0x10000       # 0x50510000, SheepMem::size = 512 KB
SHEEPMEM_END   = SHEEPMEM_BASE + 0x80000        # 0x50590000 (data grows DOWN from here)
RAM_BASE   = 0x10000000
RAM_SIZE   = 0x10000000          # [0x10000000, 0x20000000)
NATMEM     = 0x400000000000

# Known dump bases by filename hint (a dump's offset maps to THAT dump's base).
DUMP_BASES = [("rom", ROM_BASE), ("ram", RAM_BASE), ("lowmem", 0x0)]


def parse_int(s):
    s = s.strip()
    return int(s, 16) if s.lower().startswith("0x") else int(s, 0) if s.startswith("0") and s != "0" else int(s, 10)


def classify(addr):
    """Classify a guest-phys / guest-addr value into a named range."""
    if 0 <= addr < RAM_BASE:
        return f"lowmem [0,0x{RAM_BASE:x}) — NK staging / exc vectors (NOT RAM)"
    if RAM_BASE <= addr < RAM_BASE + RAM_SIZE:
        return f"mainRAM [0x{RAM_BASE:x},0x{RAM_BASE+RAM_SIZE:x})"
    if ROM_BASE <= addr < ROM_BASE + ROM_IMAGE_SIZE:
        return f"ROM-window [0x{ROM_BASE:x},0x{ROM_BASE+ROM_IMAGE_SIZE:x}) (= ROM offset 0x{addr-ROM_BASE:x})"
    if ROM_BASE + ROM_IMAGE_SIZE <= addr < SIG_STACK_BASE:
        return (f"ROM-AREA TAIL [0x{ROM_BASE+ROM_IMAGE_SIZE:x},0x{SIG_STACK_BASE:x}) — patch/mirror "
                f"space ABOVE the 4 MB ROM image. NOT in any ROM dump; do NOT quote a ROM offset.")
    if SIG_STACK_BASE <= addr < SHEEPMEM_BASE:
        return f"SIG_STACK [0x{SIG_STACK_BASE:x},0x{SHEEPMEM_BASE:x}) — emulator signal stack, NOT ROM"
    if SHEEPMEM_BASE <= addr < SHEEPMEM_END:
        return (f"SheepMem [0x{SHEEPMEM_BASE:x},0x{SHEEPMEM_END:x}) — SheepShaver-fabricated thunk/data "
                f"region, NOT ROM and not in any dump. Procedures grow UP from 0x{SHEEPMEM_BASE:x}; "
                f"SheepVar data grows DOWN from 0x{SHEEPMEM_END:x} (ThunksInit's native_op thunks are "
                f"the first data allocations, 16 B each, func = base+8). See "
                f"docs/newworld-boot/I1358-5058FFC8-DODRIVERIO-THUNK.md")
    if 0x68000000 <= addr < 0x69000000:
        return "DBAT/SR VIRTUAL window (e.g. 0x68000000->phys 0x00f00000) — TRANSLATE, do not offset"
    return "other / unmapped — verify the space explicitly"


def dump_base(spec):
    """dumpfile:PATH -> base inferred from the filename (rom/ram/lowmem)."""
    path = spec.split(":", 1)[1] if ":" in spec else spec
    low = path.lower()
    for hint, base in DUMP_BASES:
        if hint in low:
            return base, hint
    return None, None


def main():
    ap = argparse.ArgumentParser(description="SheepShaver address-space converter (forces naming the source space).")
    ap.add_argument("value", help="the address/offset (hex 0x.. or decimal)")
    ap.add_argument("--from", dest="space", required=True,
                    help="source space: va | phys | host | romoff | romaddr | dumpfile:PATH")
    a = ap.parse_args()
    try:
        v = parse_int(a.value)
    except ValueError:
        sys.exit(f"addr.py: cannot parse value {a.value!r}")
    space = a.space

    phys = None
    notes = []
    if space == "phys":
        phys = v
    elif space == "host":
        phys = v - NATMEM
        notes.append(f"host 0x{v:x} - NATMEM 0x{NATMEM:x} = phys 0x{phys:x}")
    elif space == "romoff":
        # a ROM file offset -> ROM addr (which is the guest addr of ROM); NOT a physical RAM address
        phys = ROM_BASE + v
        notes.append(f"ROM offset 0x{v:x} -> ROM addr 0x{phys:x} (NOT a physical RAM address)")
    elif space == "romaddr":
        phys = v
        notes.append(f"ROM addr 0x{v:x} -> ROM offset 0x{v-ROM_BASE:x}")
    elif space.startswith("dumpfile"):
        base, hint = dump_base(space)
        if base is None:
            sys.exit("addr.py: dumpfile base unknown — name the file with rom/ram/lowmem, or use --from romoff/phys directly.")
        phys = base + v
        notes.append(f"dump offset 0x{v:x} + dump base 0x{base:x} ({hint}) = 0x{phys:x} — a dump offset is NEVER a bare physical address")
    elif space == "va":
        print(f"value 0x{v:x} is a guest VIRTUAL address.")
        print(f"  range-class: {classify(v)}")
        print("  -> needs MMU translation (BAT/SR), NOT a static offset. If it's in a DBAT window,")
        print("     translate via the live SR/BAT (e.g. 0x68000000->phys 0x00f00000); do NOT just add a base.")
        return
    else:
        sys.exit(f"addr.py: unknown --from {space!r} (va|phys|host|romoff|romaddr|dumpfile:PATH)")

    host = phys + NATMEM
    print(f"input: 0x{v:x}  --from {space}")
    for n in notes:
        print(f"  note: {n}")
    print(f"  guest-phys : 0x{phys:x}")
    print(f"  host       : 0x{host:x}   (phys + NATMEM 0x{NATMEM:x})")
    if ROM_BASE <= phys < ROM_BASE + ROM_SIZE:
        print(f"  ROM offset : 0x{phys-ROM_BASE:x}")
    print(f"  range-class: {classify(phys)}")


if __name__ == "__main__":
    main()
