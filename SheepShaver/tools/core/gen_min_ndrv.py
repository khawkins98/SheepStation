#!/usr/bin/env python3
# gen_min_ndrv.py — S40 stage-1: emit a MINIMAL CFM PEF 'ndrv' (native driver) blob
# for injection as the boot storage node's "driver,AAPL,MacOS,PowerPC" property.
#
# Goal (stage-1 ONLY): a PEF that CFM loads+prepares cleanly, exports a
# DriverDescription ('mtej') with driverRuntime bit0 (kDriverIsLoadedUponDiscovery)
# set + a block-storage service category so the native-driver loader at 0x50001980
# matches+registers it and sets [-$b(a6)] (the loop's completion flag). It does NOT
# do real disk I/O — DoDriverIO is a no-op returning noErr (stage-2 = host-file bridge).
#
# PEF format ref: Inside Mac "Mac OS Runtime Architectures" ch.7 (PEF) +
# "Designing PCI Cards and Drivers" (DriverDescription/nDriverRuntime).
# Built minimally: NO imports, NO relocations (DriverDescription is self-contained,
# position-independent flat data; DoDriverIO is a leaf returning noErr).
import struct, sys

BE = '>'
def u32(x): return struct.pack(BE+'I', x & 0xFFFFFFFF)
def u16(x): return struct.pack(BE+'H', x & 0xFFFF)
def u8(x):  return struct.pack(BE+'B', x & 0xFF)
def fourcc(s): return s.encode('mac-roman')

# ---- DriverDescription (data section), matches Ethernet.cpp layout ----
# struct: sig(4) descVer(4) nameInfoStr[32] version(4) driverRuntime(4)
#         driverName[32] reserved[8*4] nServices(4) serviceCategory(4)
#         serviceType(4) serviceVersion(4)
def pstr(s, n):
    b = bytes([len(s)]) + s.encode('mac-roman')
    return b + b'\x00' * (n - len(b))

KDRIVER_IS_LOADED_UPON_DISCOVERY = 1   # bit0 — the [+0x2c]&1 the loader checks
KDRIVER_IS_OPENED_UPON_LOAD      = 2
desc  = fourcc('mtej')              # driverDescSignature
desc += u32(0)                      # driverDescVersion
desc += pstr('s40-disk', 32)        # nameInfoStr (pascal)
desc += u32(0x01008000)             # version V1.0.0final
desc += u32(KDRIVER_IS_LOADED_UPON_DISCOVERY)  # driverRuntime  <-- bit0 set
desc += pstr('.s40disk', 32)        # driverName (unit name)
desc += b'\x00' * 32                # reserved[8]
desc += u32(1)                      # nServices
desc += fourcc('blok')              # serviceCategory = block storage (kServiceCategoryBlockStorage)
desc += fourcc('disk')              # serviceType
desc += u32(0x01000000)             # serviceVersion V1.0.0
DATA = desc

# ---- code section: a no-op DoDriverIO (li r3,0 ; blr) ----
# 0x38600000 = li r3,0 (noErr) ; 0x4E800020 = blr
CODE = u32(0x38600000) + u32(0x4E800020)

# ---- loader section (minimal: no imports, 1 export = TheDriverDescription) ----
# LoaderInfoHeader (56 bytes) + (no imports) + (no relocs) + strings + export hash.
# main/init/term = -1 (none statically run; DriverDescription is data export).
# We export ONE symbol: "TheDriverDescription" (the loader/DLL finds it by name).
EXPORT_NAME = b'TheDriverDescription'
# loader strings: just the export name (offset 0)
LSTRINGS = EXPORT_NAME + b'\x00'
# export hash table: power=0 (1 slot). Chains: 1 export.
# Hash table entry: (chainCount<<18 | firstExportIndex) — 1 entry, 1 export.
exportHashTablePower = 0
EXPORT_HASH = u32((1 << 18) | 0)        # 1 chain entry, index 0
# export key table: hashword per export (chainCount/hash)
def pef_hash(name):
    h = len(name) << 16
    if name:
        h ^= (name[0] << 8) ^ name[-1]   # simplified PEF hash seed (len + ends)
    return h & 0xFFFFFFFF
EXPORT_KEY = u32(pef_hash(EXPORT_NAME))
# exported symbol: classAndName(4: class<<24 | nameOffset) + sectionOffset(4) + sectionIndex(2)
# class 0x00 = code/data symbol (TVector not needed for a data export); data section index=1
EXPORTED_SYM = u32((0x00 << 24) | 0) + u32(0) + u16(1)   # nameOff=0, secOff=0, secIndex=1(data)

# LoaderInfoHeader
loader  = u32(0xFFFFFFFF)  # mainSection (-1 none)
loader += u32(0)           # mainOffset
loader += u32(0xFFFFFFFF)  # initSection (-1)
loader += u32(0)           # initOffset
loader += u32(0xFFFFFFFF)  # termSection (-1)
loader += u32(0)           # termOffset
loader += u32(0)           # importedLibraryCount
loader += u32(0)           # totalImportedSymbolCount
loader += u32(0)           # relocSectionCount
loader += u32(0)           # relocInstrOffset
# offsets below are relative to the start of the loader section
# layout after header: [strings][exportHash][exportKey][exportedSym]
HDR = 56
off_strings   = HDR
off_hash      = off_strings + len(LSTRINGS)
# hash region must be 4-aligned
pad1 = (-off_hash) % 4
off_hash += pad1
off_key       = off_hash + len(EXPORT_HASH)
off_sym       = off_key + len(EXPORT_KEY)
loader += u32(off_strings)            # loaderStringsOffset
loader += u32(off_hash)               # exportHashOffset
loader += u32(exportHashTablePower)   # exportHashTablePower
loader += u32(1)                      # exportedSymbolCount
LOADER = loader + LSTRINGS + (b'\x00'*pad1) + EXPORT_HASH + EXPORT_KEY + EXPORTED_SYM

# ---- assemble container ----
SECCOUNT = 3
HEADER_SZ = 40
SECHDR_SZ = 28
body_off = HEADER_SZ + SECCOUNT*SECHDR_SZ
def align4(x): return x + ((-x) % 4)
code_off = align4(body_off)
data_off = align4(code_off + len(CODE))
load_off = align4(data_off + len(DATA))
total    = load_off + len(LOADER)

def sechdr(nameOff, defAddr, totalSize, unpacked, packed, contOff, kind, share, alignv):
    return (u32(nameOff)+u32(defAddr)+u32(totalSize)+u32(unpacked)+u32(packed)
            +u32(contOff)+u8(kind)+u8(share)+u8(alignv)+u8(0))

hdr  = fourcc('Joy!')+fourcc('peff')+fourcc('pwpc')+u32(1)
hdr += u32(0)+u32(0)+u32(0)+u32(0)        # dateTime, old/old/cur version
hdr += u16(SECCOUNT)+u16(SECCOUNT)+u32(0) # sectionCount, instSectionCount, reservedA

# section kinds: 0=code(exec,readonly), 1=unpacked data, 4=loader
sects  = sechdr(0xFFFFFFFF, 0, len(CODE), len(CODE), len(CODE), code_off, 0, 1, 4)
sects += sechdr(0xFFFFFFFF, 0, len(DATA), len(DATA), len(DATA), data_off, 1, 1, 4)
sects += sechdr(0xFFFFFFFF, 0, len(LOADER), len(LOADER), len(LOADER), load_off, 4, 1, 4)

blob = bytearray(total)
blob[0:len(hdr)] = hdr
blob[HEADER_SZ:HEADER_SZ+len(sects)] = sects
blob[code_off:code_off+len(CODE)] = CODE
blob[data_off:data_off+len(DATA)] = DATA
blob[load_off:load_off+len(LOADER)] = LOADER

# emit C header
out = sys.argv[1] if len(sys.argv)>1 else 'src/include/s40_min_ndrv.h'
with open(out,'w') as f:
    f.write('// GENERATED by tools/gen_min_ndrv.py — S40 stage-1 minimal CFM PEF ndrv.\n')
    f.write('// Injected as the boot storage node\'s "driver,AAPL,MacOS,PowerPC" property.\n')
    f.write('#ifndef S40_MIN_NDRV_H\n#define S40_MIN_NDRV_H\n')
    f.write('static const unsigned char s40_min_ndrv[] = {\n')
    for i in range(0,len(blob),16):
        f.write('  '+','.join('0x%02x'%b for b in blob[i:i+16])+',\n')
    f.write('};\n')
    f.write('static const unsigned int s40_min_ndrv_len = %d;\n'%len(blob))
    # also emit the DriverDescription as a SEPARATE "driver-descriptor" property
    f.write('static const unsigned char s40_driver_desc[] = {\n')
    for i in range(0,len(DATA),16):
        f.write('  '+','.join('0x%02x'%b for b in DATA[i:i+16])+',\n')
    f.write('};\n')
    f.write('static const unsigned int s40_driver_desc_len = %d;\n'%len(DATA))
    f.write('#endif\n')
print('wrote %s (%d bytes PEF, %d bytes desc)'%(out,len(blob),len(DATA)))
print('  code@%d data@%d loader@%d total=%d'%(code_off,data_off,load_off,total))
