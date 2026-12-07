#!/usr/bin/env python3
"""PTEG-index containment test (#1151 Task 3 discriminator).

PPC-32 PTE: w0 = V(31) | VSID(30..7) | H(6) | API(5..0)
It must live in PTEG index (hash & pteg_mask) where
    hash = (VSID & 0x7FFFF) ^ page_index          (H=0)
    hash = ~((VSID & 0x7FFFF) ^ page_index)       (H=1)
page_index is 16 bits: top 6 = API (recorded), low 10 free.  The free low 10
bits cover hash bits 0..9 exactly once, so containment is decided entirely by
hash bits >=10:
    hash_hi = ((VSID&0x7FFFF)>>10) ^ API      (H=0)
    hash_hi = ~(...) & 0x1FF                  (H=1)
    require (hash_hi & htabmask) == ((pteg_index>>10) & htabmask)
That is a popcount(htabmask)-bit test: 5 bits (32768 PTEGs) -> random data
passes ~3.125%; 6 bits (65536 PTEGs) -> ~1.5625%.  A genuine hashed page table
passes 100%.  Self-validating; needs no external ground truth."""
import struct,sys,os

def run(path, sdr1, label=None, table_bytes=None):
    htabmask = sdr1 & 0x1FF
    nptegs   = (htabmask + 1) << 10
    b=open(path,'rb').read(); n=len(b)//4
    w=struct.unpack('>%dI'%n,b[:n*4])
    tot=hit=0
    for i in range(0,n-1,2):
        w0=w[i]
        if not (w0 & 0x80000000): continue
        tot+=1
        vsid19=((w0>>7)&0xFFFFFF)&0x7FFFF
        api=w0&0x3F
        hi=((vsid19>>10)^api)&0x1FF
        if (w0>>6)&1: hi=(~hi)&0x1FF
        pteg=((i*4)//64) & (nptegs-1)
        if (hi & htabmask)==((pteg>>10)&htabmask): hit+=1
    lab=label or os.path.basename(path)
    exp=100.0/(htabmask+1)
    print("%-48s ptegs=%-6d V-set=%-8d contained=%-8d %6.2f%%  (chance %.2f%%)"
          %(lab,nptegs,tot,hit,(100.0*hit/tot) if tot else 0.0,exp))
    return tot,hit
