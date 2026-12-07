import capstone

def search_rom(filepath, base=0x50000000):
    with open(filepath, 'rb') as f:
        code = f.read()
    md = capstone.Cs(capstone.CS_ARCH_M68K, capstone.CS_MODE_BIG_ENDIAN)
    md.skipdata = True
    
    for i in md.disasm(code, base):
        if "b9e" in i.op_str.lower() and not "tst" in i.mnemonic.lower() and not "cmp" in i.mnemonic.lower():
            print(f"{i.address:#010x}: {i.mnemonic} {i.op_str}")

search_rom('/tmp/rom901.bin')
