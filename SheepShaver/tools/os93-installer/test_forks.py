"""Run the guest's exact fork comparison on a host fake File Manager.

This covers the adoption boundary without a GUI or a guest boot.
"""
import pathlib
import shutil
import subprocess
import tempfile
import unittest


class ForkAdoptionTests(unittest.TestCase):
    def test_preflight_has_no_staging_writes_and_one_install_dialog(self):
        source = pathlib.Path(__file__).with_name('install.c').read_text()
        prepare = source[source.index('static OSErr prepare('):source.index('static OSErr create_stage(')]
        self.assertNotIn('FSpCreate(', prepare)
        self.assertNotIn('FSpDelete(', prepare)
        marker = source[source.index('static OSErr prepare_marker('):source.index('static OSErr write_marker(')]
        self.assertNotIn('FSpCreate(', marker)
        main = source[source.index('int main(void)'):]
        # Capability query happens before any volume scan or writes.
        self.assertLess(main.index('gt_query_machine_enhanced()'), main.index('find_target('))
        # The unchanged runner clicks Install once and then waits for Restart.
        self.assertEqual(main.count('gt_confirm('), 1)
        self.assertIn('EqualString(name, "\\pSheepStation", true, true)', source)
        self.assertIn('"\\p:OS Upgrades:StartupScreen"', source)
        self.assertIn('"\\p:Applications:SheepBatchImage"', source)
        self.assertIn('"\\p:Pointer:SheepStation Pointer"', source)
        dialog = pathlib.Path(__file__).with_name('install.r.in').read_text()
        self.assertIn('One-way upgrade: no uninstall.', dialog)
        self.assertIn('"Install SheepStation OS 9.3"', dialog)
        self.assertIn('"Install SheepStation OS 9.3 on ^0"', dialog)
        self.assertNotIn('Beta 1', dialog)
        self.assertIn('Pre-install Guest Tools', dialog)
        self.assertIn('Interactive tools (Install Certificate, Set Time Zone, Setup Printer)', dialog)
        self.assertIn('"SHEEPSTATION-OS-RECEIPT/1"', dialog)

    @unittest.skipUnless(shutil.which('cc'), 'host C compiler required')
    def test_exact_forks_and_io_failures(self):
        source = pathlib.Path(__file__).with_name('install.c').read_text()
        comparison = source[source.index('static OSErr equal_fork('):source.index('static OSErr prepare(')]
        marker = source[source.index('static const char *marker_text('):source.index('static OSErr prepare_marker(')]
        harness = r'''
#include <assert.h>
#include <string.h>
typedef int OSErr;
typedef int Boolean;
typedef struct { int id; } FSSpec;
typedef struct { int fdType, fdCreator, fdFlags; } FInfo;
static FInfo info = {'TEXT', 'SSOS', 0};
static OSErr FSpGetFInfo(FSSpec *s, FInfo *out) { (void)s; *out=info; return 0; }
enum { noErr=0, dupFNErr=-48, ioErr=-36, paramErr=-50, fsRdPerm=1 };
static const char *forks[4] = {"abc", "abc", "rsrc", "rsrc"};
static long sizes[4] = {3,3,4,4}, positions[4];
static int fail_read, fail_close;
static OSErr FSpOpenDF(FSSpec *s, int perm, short *ref) {
    (void)perm; *ref=s->id; positions[*ref]=0; return 0;
}
static OSErr FSpOpenRF(FSSpec *s, int perm, short *ref) {
    OSErr e=FSpOpenDF(s,perm,ref); *ref+=2; positions[*ref]=0; return e;
}
static OSErr GetEOF(short ref, long *size) { *size=sizes[ref]; return 0; }
static OSErr FSRead(short ref, long *n, void *out) {
    if(fail_read) return ioErr;
    memcpy(out, forks[ref]+positions[ref], *n); positions[ref]+=*n; return 0;
}
static OSErr FSClose(short ref) { (void)ref; return fail_close ? ioErr : 0; }
'''
        cases = r'''
int main(void) {
    FSSpec a={0}, b={1};
    assert(equal_fork(&a,&b,0)==0 && equal_fork(&a,&b,1)==0);
    forks[1]="abd"; assert(equal_fork(&a,&b,0)==dupFNErr); forks[1]="abc";
    forks[3]="rsrx"; assert(equal_fork(&a,&b,1)==dupFNErr); forks[3]="rsrc";
    sizes[1]=2; assert(equal_fork(&a,&b,0)==dupFNErr); sizes[1]=3;
    sizes[3]=0; assert(equal_fork(&a,&b,1)==dupFNErr);
    sizes[2]=0; assert(equal_fork(&a,&b,1)==0);
    fail_read=1; assert(equal_fork(&a,&b,0)==ioErr); fail_read=0;
    fail_close=1; assert(equal_fork(&a,&b,0)==ioErr);
    fail_close=0;
    const char *r11 = "SHEEPSTATION-OS-RECEIPT/1\rOS=9.3\rAPP=1\rGT_PREINSTALLED=1\r";
    const char *r10 = "SHEEPSTATION-OS-RECEIPT/1\rOS=9.3\rAPP=1\rGT_PREINSTALLED=0\r";
    const char *r01 = "SHEEPSTATION-OS-RECEIPT/1\rOS=9.3\rAPP=0\rGT_PREINSTALLED=1\r";
    const char *r00 = "SHEEPSTATION-OS-RECEIPT/1\rOS=9.3\rAPP=0\rGT_PREINSTALLED=0\r";
    forks[0]=r11; sizes[0]=(long)strlen(r11); sizes[2]=0;
    assert(check_marker(&a,1,1)==0);
    assert(check_marker(&a,1,0)==dupFNErr);
    assert(check_marker(&a,0,1)==dupFNErr);
    forks[0]=r10; sizes[0]=(long)strlen(r10); assert(check_marker(&a,1,0)==0);
    forks[0]=r01; sizes[0]=(long)strlen(r01); assert(check_marker(&a,0,1)==0);
    forks[0]=r00; sizes[0]=(long)strlen(r00); assert(check_marker(&a,0,0)==0);
    forks[0]="SHEEPSTATION-OS-RECEIPT/1\rOS=9.3\rAPP=0\rGT_PREINSTALLED=0\n";
    assert(check_marker(&a,0,0)==dupFNErr);
    forks[0]=r00; sizes[0]=(long)strlen(r00)+1; assert(check_marker(&a,0,0)==dupFNErr);
    sizes[0]=(long)strlen(r00);
    sizes[2]=1; assert(check_marker(&a,0,0)==dupFNErr); sizes[2]=0;
    info.fdFlags=0x4000; assert(check_marker(&a,0,0)==dupFNErr); info.fdFlags=0;
    info.fdCreator='ttxt'; assert(check_marker(&a,0,0)==dupFNErr); info.fdCreator='SSOS';
    info.fdType='APPL'; assert(check_marker(&a,0,0)==dupFNErr); info.fdType='TEXT';
    fail_read=1; assert(check_marker(&a,0,0)==ioErr);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory)
            (path / 'compare.c').write_text(harness + comparison + marker + cases)
            subprocess.run(['cc', '-Wall', '-Wextra', '-Werror', '-Wno-four-char-constants', str(path / 'compare.c'),
                            '-o', str(path / 'compare')], check=True)
            subprocess.run([str(path / 'compare')], check=True)


if __name__ == '__main__':
    unittest.main()
