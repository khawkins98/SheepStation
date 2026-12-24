#!/usr/bin/env python3
"""Compile actual native ATI metadata readers against adversarial guest memory.

No guest assets or emulator launch. The production per-page read policy and
production palette/identity functions are used unchanged; only memory/VM edges
are fixture callbacks.
"""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
SOURCE = ROOT / 'SheepShaver/src/SDL/video_sdl3.cpp'


def production_functions():
    s = SOURCE.read_text()
    names = ['ns_ati_read_metadata_bytes', 'ns_ati_metadata_u32',
             'ns_ati_metadata_u16', 'ns_ati_read_metadata_u32',
             'ns_ati_read_pixmap_metadata', 'ns_ati_pixmap_metadata_unchanged',
             'ns_ati_read_live_clut']
    parts = []
    for name in names:
        start = s.rfind('\nstatic ', 0, s.index(name + '(')) + 1
        brace = s.index('{', s.index(name + '('))
        depth = 1
        end = brace + 1
        while depth:
            if s[end] == '{': depth += 1
            if s[end] == '}': depth -= 1
            end += 1
        parts.append(s[start:end])
    return '\n'.join(parts)


PRELUDE = r'''
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "host_logical_ram_read.h"
#define EMULATED_PPC 1
using uint8=uint8_t; using uint16=uint16_t; using uint32=uint32_t;
using uint64=uint64_t; using int16=int16_t;
struct paged_mmu_arch_state_t { unsigned generation; };
static uint8 ram[0x100000], low[0x3000];
static uint32 RAMBase=0, RAMSize=sizeof(ram);
static uintptr_t VMBaseDiff=(uintptr_t)ram;
static uint64 ns_m18_natmem_emu_base=(uintptr_t)low;
static unsigned ns_s1_low_armed=1;
static volatile uint32 ns_xlate_armed=1;
static bool mmio_bus_active=true, paged=true;
static unsigned generation=1, churn=0, matches=0, flat_reads=0, phys_reads=0;
static bool always_churn=false, refuse=false;
static int arch_availability=1;static unsigned captures=0;
static uint32 logical_mmio=0xffffffffu, physical_mmio=0xffffffffu;
static int mutation=0;
static uint32 map(uint32 a) {
    if(a<0x3000) return a;
    switch(a & ~0xfffu) {
    case 0x4000: return 0x24000+(a&0xfff);
    case 0x5000: return 0x25000+(a&0xfff);
    case 0x6000: return 0x26000+(a&0xfff);
    case 0x10000: return 0x30000+(a&0xfff);
    case 0x11000: return 0x50000+(a&0xfff);
    case 0x12000: return 0x70000+(a&0xfff);
    case 0x13000: return 0x90000+(a&0xfff);
    case 0x200000: return 0xa0000+(a&0xfff);
    default: return 0xffffffffu;
    }
}
static void put(uint32 a,uint8 v) {
    if(a<0x3000) low[a]=v;
    else { auto p=ns_xlate_armed?map(a):a; assert(p<sizeof(ram)); ram[p]=v; }
}
static void put16(uint32 a,uint16 v) {put(a,v>>8);put(a+1,v);}
static void put32(uint32 a,uint32 v) {put16(a,v>>16);put16(a+2,v);}
static bool ns_bridge_span_ok(uint64 a,uint64 n) {
    return !(a&1) && a>=0x100 && a<=RAMSize && n<=RAMSize-a;
}
static bool ns_host_span_readable(uintptr_t a,uint32 n) {
    return (a>=(uintptr_t)ram && a+n<=(uintptr_t)ram+sizeof(ram)) ||
           (a>=(uintptr_t)low && a+n<=(uintptr_t)low+sizeof(low));
}
static uintptr_t vm_wrap_address(uint32 a) {return a;}
static uint8 ReadMacInt8(uint32 a) {++flat_reads; return a<0x3000?low[a]:ram[a];}
static uint32 ns_bridge_read_lowmem32(uint32 a) {
    return uint32(low[a])<<24|uint32(low[a+1])<<16|uint32(low[a+2])<<8|low[a+3];
}
static bool PagedMmuEnabled() {return paged;}
static int ns_xlate_host_thread_pa(uint32 a,uint32 *p) {
    if(a<0x3000) return 0;
    if(refuse) return -1;
    *p=map(a);return *p==0xffffffffu?-1:1;
}
static bool MMIOBusSpanIntersects(uint32 a,uint32 n) {
    return (logical_mmio>=a && uint64(logical_mmio)<uint64(a)+n) ||
           (physical_mmio>=a && uint64(physical_mmio)<uint64(a)+n);
}
static bool vm_is_mmio(uint32) {return false;}
static int pml_live_try_arch_state(paged_mmu_arch_state_t *s) {
    ++captures;s->generation=generation;
    return arch_availability==1 || (arch_availability==2 && (captures%2)==0);
}
static int pml_live_arch_state_matches(const paged_mmu_arch_state_t *s) {
    ++matches;
    if(churn || always_churn) {
        if(churn) --churn;
        ++generation;
        put(0x10080,0x77);
    }
    return s->generation==generation;
}
static uint8 vm_phys_read_memory_1(uint32 a) {
    ++phys_reads;
    uint8 v=ram[a];
    if(a==map(0x137ff) && mutation) {
        int m=mutation;mutation=0;
        if(m==1) put32(0x12ff8,99);
        if(m==2) put32(0x6000,0x10000);
    }
    return v;
}
struct NsAtiMetadataReadOps {
    bool (*is_mmio)(uint32,uint32);
    int (*xlate_host_thread_pa)(uint32,uint32*);
    bool (*try_arch_state)(void*);
    bool (*arch_state_matches)(const void*);
    bool (*read_phys_bytes)(uint32,uint32,uint8*);
    bool (*read_low_bytes)(uint32,uint32,uint8*);
};
struct NsAtiPixmapMetadata {uint32 gdH,gd,pmH,pm;uint8 header[50];};
'''

CASES = r'''
static void fixture() {
    put32(0x8a4,0x4000);put32(0x4000,0x10020);
    put32(0x10020+0x16,0x5000);put32(0x5000,0x11fd0);
    put32(0x11fd0,0x82008000);put16(0x11fd4,1280);
    put16(0x11fd0+0x20,8);put16(0x11fd0+0x22,1);put16(0x11fd0+0x24,8);
    put32(0x11fd0+0x2a,0x6000);put32(0x6000,0x12ff8);
    put32(0x12ff8,2017);put16(0x12ffc,0x8000);put16(0x12ffe,255);
    for(unsigned i=0;i<256;++i) {
        const uint32 e=0x13000+i*8;
        put16(e,0);put16(e+2,i*257);put16(e+4,(255-i)*257);put16(e+6,0x1234);
    }
}
int main(int argc,char **argv) {
    assert(argc==2);int mode=atoi(argv[1]);
    if(mode==9) ns_xlate_armed=0;
    fixture();
    uint8 b[32];memset(b,0x5a,sizeof(b));uint32 palette[256],seed=0;
    if(mode==0 || mode==9) {
        NsAtiPixmapMetadata m;
        assert(ns_ati_read_pixmap_metadata(&m));
        assert(m.gd==0x10020 && m.pm==0x11fd0);
        assert(ns_ati_read_live_clut(m.pm,palette,&seed));
        assert(seed==2017 && palette[0]==0x00ff12ff && palette[255]==0xff0012ff);
        assert(ns_ati_pixmap_metadata_unchanged(m));
        if(mode==0) assert(flat_reads==0);
        else assert(flat_reads>0 && phys_reads==0);
        unsigned before=phys_reads;
        assert(ns_ati_read_live_clut(m.pm,palette,&seed));
        if(mode==0) assert(phys_reads-before<=32); // cached palette requalifies header/identity.
    } else if(mode==1) {
        for(unsigned i=0;i<32;++i) put(0x11ff0+i,uint8(i+1));
        assert(ns_ati_read_metadata_bytes(0x11ff0,32,b));
        for(unsigned i=0;i<32;++i) assert(b[i]==i+1);
        assert(flat_reads==0);
    } else if(mode==2) {
        put(0x10080,0x11);churn=1;
        assert(ns_ati_read_metadata_bytes(0x10080,2,b));
        assert(b[0]==0x77 && matches==2 && flat_reads==0);
    } else if(mode==3) {
        always_churn=true;
        assert(!ns_ati_read_metadata_bytes(0x10080,2,b));
        assert(matches==12 && b[0]==0x5a && flat_reads==0);
    } else if(mode==4) {
        refuse=true;
        assert(!ns_ati_read_metadata_bytes(0x10080,2,b));
        assert(phys_reads==0 && flat_reads==0 && b[0]==0x5a);
    } else if(mode==5) {
        logical_mmio=0x10080;
        assert(!ns_ati_read_metadata_bytes(0x10080,2,b));
        logical_mmio=0xffffffffu;physical_mmio=map(0x10080);
        assert(!ns_ati_read_metadata_bytes(0x10080,2,b));
        assert(phys_reads==0 && flat_reads==0);
    } else if(mode==6) {
        NsAtiPixmapMetadata m;assert(ns_ati_read_pixmap_metadata(&m));
        put32(0x5000,0x10000);
        assert(!ns_ati_pixmap_metadata_unchanged(m));
    } else if(mode==7 || mode==8) {
        mutation=mode-6;
        assert(!ns_ati_read_live_clut(0x11fd0,palette,&seed));
        assert(seed==0 && flat_reads==0);
    } else if(mode==10) {
        put32(0x12ff8,0);
        assert(!ns_ati_read_live_clut(0x11fd0,palette,&seed));
        put32(0x12ff8,2017);put16(0x12ffe,0);
        assert(!ns_ati_read_live_clut(0x11fd0,palette,&seed));
        put16(0x12ffe,255);put16(0x12ffc,0);
        assert(!ns_ati_read_live_clut(0x11fd0,palette,&seed));
    } else if(mode==11) {
        NsAtiPixmapMetadata m;assert(ns_ati_read_pixmap_metadata(&m));
        put16(0x11fd0+0x20,16);
        assert(!ns_ati_pixmap_metadata_unchanged(m));
    } else if(mode==12) {
        put(0x200000,0x45);put(0x200001,0x67);
        assert(ns_ati_read_metadata_bytes(0x200000,2,b));
        assert(b[0]==0x45 && b[1]==0x67 && flat_reads==0);
        put32(0x4000,0x200000);put32(0x200016,0x5000);
        NsAtiPixmapMetadata m;assert(ns_ati_read_pixmap_metadata(&m));
        assert(m.gd==0x200000 && ns_ati_read_live_clut(m.pm,palette,&seed));
        assert(ns_ati_pixmap_metadata_unchanged(m));
    } else if(mode==13) {
        assert(!ns_ati_read_metadata_bytes(0x10081,2,b));
        assert(!ns_ati_read_metadata_bytes(0xfe,2,b));
        put32(0x5000,0x11fd1);
        NsAtiPixmapMetadata m;assert(!ns_ati_read_pixmap_metadata(&m));
    } else if(mode==14) {
        // Existing policy accepts reads if capture is unavailable both before and after.
        arch_availability=0;put(0x10080,0x31);
        assert(ns_ati_read_metadata_bytes(0x10080,2,b));
        assert(captures==2 && matches==0 && b[0]==0x31);
    } else if(mode==15) {
        // A newly available generation after an unavailable capture retries; cap remains12.
        arch_availability=2;
        assert(!ns_ati_read_metadata_bytes(0x10080,2,b));
        assert(captures==24 && matches==0 && b[0]==0x5a);
    } else abort();
    puts("PASS");
}
'''


class AtiMetadataReadTest(unittest.TestCase):
    def test_production_reader_and_palette_contracts(self):
        compiler = shutil.which('clang++') or shutil.which('c++')
        self.assertIsNotNone(compiler)
        with tempfile.TemporaryDirectory(prefix='ati-metadata-') as d:
            source = Path(d) / 'fixture.cpp'
            binary = Path(d) / 'fixture'
            source.write_text(PRELUDE + production_functions() + CASES)
            result = subprocess.run([compiler, '-std=c++17', '-Wall', '-Wextra',
                                     '-Werror', '-Wno-pointer-bool-conversion',
                                     '-fsanitize=address,undefined',
                                     '-I', str(ROOT/'SheepShaver/src/include'), str(source),
                                     '-o', str(binary)], capture_output=True, text=True, timeout=60)
            self.assertEqual(result.returncode, 0, result.stderr)
            for case in range(16):
                with self.subTest(case=case):
                    result = subprocess.run([str(binary), str(case)], capture_output=True,
                                            text=True, timeout=10)
                    self.assertEqual(result.returncode, 0, result.stderr)
                    self.assertIn('PASS', result.stdout)

    def test_rejects_flat_view_and_missing_table_qualification(self):
        compiler = shutil.which('clang++') or shutil.which('c++')
        self.assertIsNotNone(compiler)
        functions = production_functions()
        mutants = [
            ('flat', functions.replace('if (&ns_xlate_armed && ns_xlate_armed) {',
                                       'if (false) {', 1), 0),
            ('torn', functions.replace('memcmp(header, after_header, sizeof(header)) == 0',
                                       'true', 1), 7),
        ]
        with tempfile.TemporaryDirectory(prefix='ati-metadata-mutants-') as d:
            for name, body, case in mutants:
                self.assertNotEqual(body, functions)
                source = Path(d) / (name + '.cpp')
                binary = Path(d) / name
                source.write_text(PRELUDE + body + CASES)
                result = subprocess.run([compiler, '-std=c++17',
                                         '-Wno-pointer-bool-conversion', '-I',
                                         str(ROOT/'SheepShaver/src/include'), str(source), '-o',
                                         str(binary)], capture_output=True, text=True, timeout=60)
                self.assertEqual(result.returncode, 0, result.stderr)
                result = subprocess.run([str(binary), str(case)], capture_output=True,
                                        text=True, timeout=10)
                self.assertNotEqual(result.returncode, 0, name + ' unsafe mutant passed')


if __name__ == '__main__':
    unittest.main()
