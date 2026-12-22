"""Execute actual probe C with Classic API stubs; host fixture, not conformance.

Host pointers/longs retain host widths. The guest ABI header is intentionally
bypassed here; its independent contract tests and Retro68 build own that ABI.
No receipt parser or copied probe control flow participates in these tests.
"""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).parents[1] / "guest-file-mapping-probe"
SHIM = r'''
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#define NEWSHEEP_TN2011_FILE_MAPPING_H
#define false 0
#define noErr 0
#define fnfErr -43
#define ioErr -36
#define eofErr -39
#define smSystemScript 0
#define fsWrPerm 2
#define fsRdPerm 1
#define gestaltLogicalPageSize 1
#define gestaltVMAttr 2
#define gestaltFileMappingAttr 3
#define kCanReadMappedFile 1
#define kMapEntireFork -1
#define kFileViewAccessReadOnly 5
#define kNilOptions 0
typedef short OSErr;
typedef const char *ConstStr255Param;
typedef unsigned long ByteCount;
typedef void *LogicalAddress;
typedef void *BackingFileID;
typedef void *FileViewID;
typedef struct { short vRefNum; long parID; int receipt; } FSSpec;
typedef int ProcessSerialNumber;
typedef struct { long processInfoLength; FSSpec *processAppSpec; } ProcessInfoRec;
static int scenario, read_offset;
static unsigned char data[1536], mapped[1536];
OSErr GetCurrentProcess(ProcessSerialNumber *p) { *p=1; return 0; }
OSErr GetProcessInformation(ProcessSerialNumber *p, ProcessInfoRec *i) {
    (void)p; memset(i->processAppSpec,0,sizeof(FSSpec)); return 0;
}
OSErr Gestalt(int s,long *v) { *v=s==1 ? 512 : s==2 ? 9 : 1; return 0; }
OSErr FSMakeFSSpec(short v,long p,ConstStr255Param n,FSSpec *s) {
    s->vRefNum=v; s->parID=p; s->receipt=strstr(n,"Receipt")!=NULL; return 0;
}
OSErr FSpDelete(FSSpec *s) { (void)s; return 0; }
OSErr FSpCreate(FSSpec *s,long c,long t,int script) {
    (void)s; (void)c; (void)t; (void)script; return 0;
}
OSErr FSpOpenDF(FSSpec *s,int perm,short *ref) {
    *ref=s->receipt ? 3 : perm==fsWrPerm ? 1 : 2; return 0;
}
OSErr FSWrite(short ref,long *n,const void *buf) {
    static int offset;
    if(ref==3) fwrite(buf,1,(size_t)*n,stdout);
    else { memcpy(data+offset,buf,(size_t)*n); offset+=(int)*n; }
    return 0;
}
OSErr FSRead(short ref,long *n,void *buf) {
    (void)ref;
    if(scenario==1 || scenario==7 || scenario==12) return -47;
    memcpy(buf,data+read_offset,(size_t)*n);
    if((scenario==8 || scenario==13 || scenario==14) && read_offset==0) ((unsigned char *)buf)[2]^=1;
    read_offset+=(int)*n; return 0;
}
OSErr FSClose(short ref) { return ref==2 && (scenario==9 || scenario==12) ? -48 : 0; }
OSErr FSpOpenMappedFile(const FSSpec *s,int fork,int priv,BackingFileID *b) {
    (void)s; (void)fork; (void)priv; *b=(void *)1; return 0;
}
OSErr MapFileView(BackingFileID b,const void *off,ByteCount len,int access,
                 ByteCount guard,int options,LogicalAddress *base,
                 ByteCount *length,FileViewID *view) {
    (void)b; (void)off; (void)len; (void)access; (void)guard; (void)options;
    if(scenario==1 || scenario==10 || scenario==13) return -41;
    memcpy(mapped,data,sizeof(data));
    if(scenario==3) mapped[512]^=1;
    if(scenario==4) mapped[2]^=1;
    *base=scenario==11 ? NULL : mapped;
    *length=scenario==2 ? 1535 : 1536; *view=(void *)2; return 0;
}
OSErr UnmapFileView(FileViewID v) {
    (void)v; return scenario>=2 && scenario<=5 ? -42 : 0;
}
OSErr CloseMappedFile(BackingFileID b) {
    (void)b; return (scenario>=1 && scenario<=6) || scenario==10 || scenario==14 ? -44 : 0;
}
#define main probe_main
#include "PROBE_SOURCE"
#undef main
int main(int argc,char **argv) {
    if(argc!=2) return 99;
    scenario=atoi(argv[1]); return probe_main();
}
'''


class FirstFailure(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        compiler = shutil.which("cc")
        if not compiler:
            raise RuntimeError("UNMEASURED: cc required for actual-C host fixture")
        cls.temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.temp.cleanup)
        build = Path(cls.temp.name)
        for header in ("Types.h", "Files.h", "Gestalt.h", "Processes.h"):
            (build / header).write_text("/* host fixture: declarations in shim */\n")
        source = Path(os.environ.get("FMAP_HOST_SOURCE", ROOT / "file_mapping_probe.c")).resolve()
        (build / "shim.c").write_text(SHIM.replace("PROBE_SOURCE", str(source)))
        cls.binary = build / "fixture"
        subprocess.run([compiler, "-std=c99", "-Wno-unknown-escape-sequence",
                        "-Wno-multichar", "-I", str(build), "-I", str(ROOT), str(build / "shim.c"),
                        "-o", str(cls.binary)], check=True, capture_output=True, text=True, timeout=120)

    def receipt(self, scenario, stage, **statuses):
        result = subprocess.run([str(self.binary), str(scenario)], capture_output=True, text=True, timeout=30)
        self.assertEqual(result.returncode, 0 if stage == "complete" else 1)
        self.assertTrue(result.stdout.startswith("FMAP1 "), result.stdout)
        fields = dict(token.split("=", 1) for token in result.stdout.split()[1:])
        self.assertEqual(fields["verdict"], "PASS" if stage == "complete" else "FAIL")
        for key, value in statuses.items():
            self.assertEqual(fields[key], str(value), key)
        self.assertEqual(fields["stage"], stage, result.stdout)

    def test_map_then_close_and_read_fail(self):
        self.receipt(1, "map", map=-41, unmap=-32768, mapped_close=-44, read=-47, close_read=0)

    def test_map_then_close_fail(self):
        self.receipt(10, "map", map=-41, mapped_close=-44, read=0)

    def test_view_length_then_unmap_and_close_fail(self):
        self.receipt(2, "view_length", map=0, view_len=1535, unmap=-42, mapped_close=-44, read=0)

    def test_null_view(self):
        self.receipt(11, "view_length", map=0, view_len=1536, unmap=0, mapped_close=0, read=0)

    def test_boundary_then_cleanup_fail(self):
        self.receipt(3, "boundary", boundary_ok=0, unmap=-42, mapped_close=-44, read=0)

    def test_mapped_hash_then_cleanup_fail(self):
        self.receipt(4, "mapped_hash", boundary_ok=1, unmap=-42, mapped_close=-44, read=0)

    def test_unmap_is_first_failure(self):
        self.receipt(5, "unmap", boundary_ok=1, unmap=-42, mapped_close=-44, read=0)

    def test_mapped_close_is_first_failure(self):
        self.receipt(6, "mapped_close", unmap=0, mapped_close=-44, read=0)

    def test_ordinary_read_is_first_failure(self):
        self.receipt(7, "ordinary_read", unmap=0, mapped_close=0, read=-47, close_read=0)

    def test_ordinary_hash_is_first_failure(self):
        self.receipt(8, "ordinary_hash", unmap=0, mapped_close=0, read=0, close_read=0)

    def test_ordinary_close_is_first_failure(self):
        self.receipt(9, "ordinary_read", unmap=0, mapped_close=0, read=0, close_read=-48)

    def test_ordinary_read_and_close_fail(self):
        self.receipt(12, "ordinary_read", unmap=0, mapped_close=0, read=-47, close_read=-48)

    def test_map_then_ordinary_hash_fail(self):
        self.receipt(13, "map", map=-41, mapped_close=0, read=0, close_read=0)

    def test_cleanup_then_ordinary_hash_fail(self):
        self.receipt(14, "mapped_close", unmap=0, mapped_close=-44, read=0, close_read=0)

    def test_all_pass(self):
        self.receipt(0, "complete", map=0, unmap=0, mapped_close=0, read=0, close_read=0, boundary_ok=1)


if __name__ == "__main__":
    unittest.main()
