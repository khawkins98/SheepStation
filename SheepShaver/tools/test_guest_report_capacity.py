#!/usr/bin/env python3
"""Exercise the actual capacity query/report bodies; PPC ABI is cross-built separately."""
from pathlib import Path
import subprocess
import tempfile
import unittest

SOURCE = Path(__file__).parent / "guest-tools-launcher/guest_system_report.c"
HARNESS = r'''
#include <stdlib.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
/* Negative controls exit normally rather than triggering host crash reporting. */
#define assert(condition) do { if (!(condition)) { fprintf(stderr,"FAIL %s\n",#condition); exit(1); } } while (0)
typedef int16_t OSErr;
typedef uint32_t UInt32, ProcInfoType;
typedef int Boolean;
typedef void *UniversalProcPtr;
enum { noErr=0, true=1, false=0, gestaltFSAttr=1, _FSDispatch=0xA060,
 kTwoByteCode=2, kFourByteCode=3, kRegisterD0=0, kRegisterD1=1, kRegisterA0=4, kRegisterBased=2 };
/* Host mocks test typed calls, not guest packing. Production PPC static asserts
 * remain in the real source and are compiled by the pinned Retro68 target. */
typedef unsigned char Str255[256];
typedef struct { void *ioCompletion; long pfiller2; unsigned char *ioNamePtr;
 short ioVRefNum, ioVolIndex; unsigned short ioVNmAlBlks, ioVFrBlk; long ioVAlBlkSiz; } HVolumeParam;
typedef struct { HVolumeParam volumeParam; } HParamBlockRec;
typedef struct { UInt32 hi,lo; } GTVolumeWide;
typedef struct { HVolumeParam legacy; GTVolumeWide total_bytes,free_bytes; } GTXVolumeParam;
static long fs_attr;
static OSErr gestalt_error, extended_error;
static uint64_t total_bytes, free_bytes;
static short returned_vref;
static unsigned calls;
static OSErr Gestalt(int selector,long *out) { assert(selector==gestaltFSAttr); *out=fs_attr; return gestalt_error; }
static UniversalProcPtr GetOSTrapAddress(int trap) { assert(trap==0xA060); return (void *)(uintptr_t)0x1234; }
static long CallOSTrapUniversalProc(UniversalProcPtr trap,ProcInfoType info,...) {
 va_list ap; va_start(ap,info); UInt32 selector=va_arg(ap,UInt32), word=va_arg(ap,UInt32);
 GTXVolumeParam *p=va_arg(ap,GTXVolumeParam *); va_end(ap);
 assert(trap==(void *)(uintptr_t)0x1234 && info==0x02671822 && selector==0x12 && word==0xA060);
 assert(!p->legacy.ioCompletion && !p->legacy.pfiller2 && !p->legacy.ioNamePtr);
 assert(p->legacy.ioVolIndex==0 && p->legacy.ioVRefNum==-7); ++calls;
 p->legacy.ioVRefNum=returned_vref;
 p->total_bytes=(GTVolumeWide){total_bytes>>32,total_bytes};
 p->free_bytes=(GTVolumeWide){free_bytes>>32,free_bytes}; return extended_error;
}
typedef struct { char data[8192]; unsigned used; } ReportBuf;
static void rb_printf(ReportBuf *b,const char *fmt,...) {
 va_list ap;va_start(ap,fmt);int n=vsnprintf(b->data+b->used,sizeof b->data-b->used,fmt,ap);va_end(ap);
 assert(n>=0 && (unsigned)n<sizeof b->data-b->used);b->used+=(unsigned)n;
}
static void gt_pstr_to_cstr(const unsigned char *p,char *out,size_t cap) {
 assert(cap>p[0]);memcpy(out,p+1,p[0]);out[p[0]]=0;
}
static OSErr PBHGetVInfoSync(HParamBlockRec *p) {
 if(p->volumeParam.ioVolIndex!=1)return -35;
 memcpy(p->volumeParam.ioNamePtr,"\006Glider",7);p->volumeParam.ioVRefNum=-7;
 p->volumeParam.ioVNmAlBlks=12288;p->volumeParam.ioVFrBlk=99;p->volumeParam.ioVAlBlkSiz=4096;return noErr;
}
/*PRODUCTION*/
static void reset(void) {
 fs_attr=1L<<5;gestalt_error=extended_error=0;calls=0;returned_vref=-7;
 total_bytes=UINT64_C(4294967296);free_bytes=UINT64_C(3221225472);
}
int main(void) {
 char number[21];
 volume_bytes_decimal(0,number);assert(!strcmp(number,"0"));
 volume_bytes_decimal(UINT64_MAX,number);assert(!strcmp(number,"18446744073709551615"));
 volume_bytes_decimal(UINT64_C(4294967299),number);assert(!strcmp(number,"4294967299"));
 GTVolumeCapacity c;reset();query_volume_capacity(-7,&c);
 assert(c.available && c.attempted && calls==1 && c.total_bytes==total_bytes && c.free_bytes==free_bytes);
 reset();total_bytes=UINT64_C(0x180000007);free_bytes=UINT64_C(0x100000003);query_volume_capacity(-7,&c);
 assert(c.available && c.total_bytes==total_bytes && c.free_bytes==free_bytes);
 reset();fs_attr=0;query_volume_capacity(-7,&c);assert(!calls && !c.attempted && !c.available);
 reset();gestalt_error=-555;query_volume_capacity(-7,&c);assert(!calls && !c.available && c.gestalt_error==-555);
 reset();extended_error=-50;query_volume_capacity(-7,&c);assert(calls==1 && !c.available && c.extended_error==-50);
 reset();free_bytes=total_bytes+1;query_volume_capacity(-7,&c);assert(!c.available);
 reset();total_bytes=free_bytes=0;query_volume_capacity(-7,&c);assert(!c.available);
 reset();returned_vref=-8;query_volume_capacity(-7,&c);assert(!c.available);
 reset();total_bytes=6*1024*1024;free_bytes=396*1024;ReportBuf b={0};append_volumes_info(&b);
 assert(strstr(b.data,"405504 bytes free / 6291456 bytes total"));
 assert(strstr(b.data,"legacy result=0 allocBlocks=12288 freeBlocks=99 blockBytes=4096"));
 assert(!strstr(b.data,"48 MB"));
 assert(strstr(b.data,"rawFreeWords=00000000:00063000 rawTotalWords=00000000:00600000"));
 reset();fs_attr=0;memset(&b,0,sizeof b);append_volumes_info(&b);
 assert(strstr(b.data,"Capacity unavailable") && strstr(b.data,"extended not queried") && !calls);
 reset();extended_error=-50;memset(&b,0,sizeof b);append_volumes_info(&b);
 assert(strstr(b.data,"Capacity unavailable") && strstr(b.data,"extended result=-50") && strstr(b.data,"byte counts unavailable"));
 puts("PASS production capacity query/report; runtime guest result UNMEASURED");return 0;
}
'''


class GuestReportCapacity(unittest.TestCase):
    def test_production_bodies_and_mutants(self):
        source = SOURCE.read_text()
        constants = source[source.index("enum {\n    kGTXGetVolInfoSelector"):source.index("_Static_assert(kGTVolumeProcInfo")]
        query = source[source.index("typedef struct GTVolumeCapacity"):source.index("enum { kOnSystemDisk")]
        report = source[source.index("static void append_volumes_info"):source.index("static void append_timezone_info")]
        self.assertNotIn("%ll", report, "pinned guest newlib has no long-long printf support")
        production = constants + query + report
        mutants = {
            "decimal digits": ("value % 10ULL", "value % 8ULL"),
            "D1 glue": ("kGTVolumeD0Info | kGTVolumeD1Info | kGTVolumeA0Info", "kGTVolumeD0Info | kGTVolumeA0Info"),
            "capability": ("!(out->fs_attributes & (1UL << kGTSupports2TBVolumesBit))", "0"),
            "wide totals": ("xp.total_bytes.hi << 32", "xp.total_bytes.hi << 16"),
            "free bound": ("out->free_bytes <= out->total_bytes", "1"),
            "volume identity": ("out->returned_vref == vref", "1"),
        }
        with tempfile.TemporaryDirectory(prefix="guest-report-capacity-") as temp:
            path = Path(temp)
            for name, mutation in [("production", None), *mutants.items()]:
                body = production
                if mutation:
                    old, new = mutation
                    self.assertEqual(body.count(old), 1)
                    body = body.replace(old, new)
                fixture = path / "fixture.c"
                fixture.write_text(HARNESS.replace("/*PRODUCTION*/", body))
                binary = path / "fixture"
                subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", str(fixture), "-o", str(binary)],
                               check=True, capture_output=True, timeout=30)
                result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=10)
                self.assertEqual(result.returncode == 0, name == "production", result.stderr)
                print(result.stdout.strip() if name == "production" else f"mutation rejected: {name}")


if __name__ == "__main__":
    unittest.main()
