# SPDX-License-Identifier: MIT
"""Create an open PPC reset ROM. No guest launch or architectural host pokes."""
import json, struct
from pathlib import Path
BASE = 0xfff00000

def spr(rs, number, xo=467):
    return (31 << 26) | (rs << 21) | ((number & 31) << 16) | ((number >> 5) << 11) | (xo << 1)

def build(out):
    out = Path(out)
    words = {BASE + 0x100 + 4*i: 0x38000000 | (i << 21) | (0x100+i) for i in range(32)}
    pc = BASE + 0x180
    def emit(word):
        nonlocal pc
        here = pc; words[pc] = word; pc += 4
        return here
    emit(0x3c200001)  # lis r1,1: owned RAM at0x10000
    emit(0x3c801234); emit(0x60845678)  # r4=0x12345678
    # Use only architectural SO/OV/CA bits for this readback control; reserved
    # bits must not make a zero ambiguous. This is not a DEC preservation mask.
    emit(0x3d60e000)  # r11=0xe0000000
    for reg, number in [(11,1),(12,8),(13,9),(14,272),(15,273),(16,274),(17,275)]:
        emit(spr(reg,number))
    emit(0x7d6ff120)  # mtcrf255,r11
    sites = {}
    sites['mflr'] = emit(spr(20,8,339))
    sites['mfctr'] = emit(spr(21,9,339))
    sites['mfxer'] = emit(spr(22,1,339))
    sites['readback'] = pc
    sites['store'] = emit(0x90810000)
    sites['load'] = emit(0x80a10000)
    sites['alu'] = emit(0x38c50001)
    branch = emit(0)
    pc = BASE+0x240
    words[branch] = 0x48000000 | ((pc-branch) & 0x03fffffc)
    sites['chained'] = emit(0x60000000)
    sites['store2'] = emit(0x90c10004)
    sites['load2'] = emit(0x80e10004)
    emit(spr(9,83,339))  # mfmsr r9 is a different XO/form
    words[pc-4] = 0x7d2000a6
    emit(spr(9,27))
    emit(0x3d40fff0); emit(0x614a0400); emit(spr(10,26))
    sites['rfi'] = emit(0x4c000064)
    pc = BASE+0x400
    sites['resume'] = emit(0x60000000)
    emit(0x39080001)
    emit(0x480000f8)
    sites['park'] = BASE+0x500; words[sites['park']] = 0x48000000
    image = bytearray(struct.pack('>I',0x60000000)*(1024*1024//4))
    for addr,word in words.items(): image[addr-BASE:addr-BASE+4]=struct.pack('>I',word)
    (out/'fixture.rom').write_bytes(image)
    layout = {'base':BASE,'sites':sites,'words':{str(k):v for k,v in sorted(words.items())},'ram':0x10000,'expected_values':[0x12345678,0x12345679]}
    (out/'layout.json').write_text(json.dumps(layout,indent=2)+'\n')
    return layout
if __name__ == '__main__':
    import sys
    build(sys.argv[1])
