import struct

def search_trap_table(filepath):
    with open(filepath, 'rb') as f:
        code = f.read()
    
    # OS Traps: 0xA000 - 0xA0FF
    # Tool Traps: 0xA800 - 0xABFF
    # We found the trap table at 0x500a9400. Let's assume that's ToolTraps.
    # 0x500a9400 + 4*0 = A800
    
    table_start = 0x500a9400 - 0x50000000
    
    callers = {
        0x00066f08: "GetResourceWrapper",
        0x00066cc6: "CloseResFileWrapper",
        0x00065cfa: "GetResource",
        0x00067164: "CloseResFile",
    }
    
    for i in range(table_start, table_start + 0x400*4, 4):
        val = struct.unpack_from('>I', code, i)[0]
        trap_num = 0xA800 + (i - table_start) // 4
        if val > 0:
            for c, name in callers.items():
                if val == c:
                    print(f"Trap {trap_num:#06x} at ROM {val:#010x} contains {name} ({c:#010x})")

search_trap_table('/tmp/rom901.bin')
