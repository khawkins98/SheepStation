import capstone
import sys
import argparse

def search_rom(filepath, term, base=0x50000000):
    try:
        with open(filepath, 'rb') as f:
            code = f.read()
    except Exception as e:
        print(f"Error reading ROM: {e}")
        return
        
    md = capstone.Cs(capstone.CS_ARCH_M68K, capstone.CS_MODE_BIG_ENDIAN)
    md.skipdata = True
    
    for i in md.disasm(code, base):
        if term.lower() in i.op_str.lower() or term.lower() in i.mnemonic.lower():
            print(f"{i.address:#010x}: {i.mnemonic} {i.op_str}")

if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--rom", default="/tmp/rom901.bin", help="Path to ROM file")
    parser.add_argument("term", help="Term to search for in disassembly")
    
    args = parser.parse_args()
    search_rom(args.rom, args.term)
