import capstone
import sys
import argparse

def disasm_rom(filepath, start, size, base=0x50000000):
    try:
        with open(filepath, 'rb') as f:
            code = f.read()
    except Exception as e:
        print(f"Error reading ROM: {e}")
        return
        
    md = capstone.Cs(capstone.CS_ARCH_M68K, capstone.CS_MODE_BIG_ENDIAN)
    md.skipdata = True
    
    start_offset = start - base
    end_offset = start_offset + size
    if start_offset < 0 or end_offset > len(code):
        print(f"Invalid offset. Start: {start:#010x}, Base: {base:#010x}")
        return
        
    slice_data = code[start_offset:end_offset]
    for i in md.disasm(slice_data, start):
        print(f"{i.address:#010x}: {i.mnemonic} {i.op_str}")

if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--rom", default="/tmp/rom901.bin", help="Path to ROM file")
    parser.add_argument("start", type=lambda x: int(x, 16), help="Start address (hex)")
    parser.add_argument("size", type=lambda x: int(x, 16), default=0x40, nargs='?', help="Size to disassemble (hex)")
    
    args = parser.parse_args()
    disasm_rom(args.rom, args.start, args.size)
