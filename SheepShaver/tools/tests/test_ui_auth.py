"""Actual first-stage reader/binding controls; synthetic bytes are not guest identity."""
from pathlib import Path
import os
import platform
import subprocess
import tempfile
import unittest
ROOT = Path(__file__).resolve().parents[2]
class UiAuthTest(unittest.TestCase):
    def run_binding(self, mutation=None):
        source = (ROOT / 'src/kpx_cpu/src/cpu/ppc/ppc-cpu-observers.cpp').read_text()
        body = source[source.index('/* #1419 UI AUTH BEGIN'):source.index('/* #1419 UI AUTH END */')]
        header = (ROOT / 'src/kpx_cpu/src/cpu/ppc/ui_auth.h').read_text()
        if mutation:
            where, old, new = mutation
            text = body if where == 'body' else header
            self.assertEqual(text.count(old), 1)
            text = text.replace(old, new)
            if where == 'body': body = text
            else: header = text
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)
            (path / 'ui_auth.h').write_text(header)
            fixture = (ROOT / 'tools/tests/ui-auth-test.cpp').read_text().replace('/* ACTUAL_BINDING */', body)
            (path / 'test.cpp').write_text(fixture)
            cmd = [os.environ.get('NS_UI_TEST_CXX', 'c++'), '-std=c++11', '-pthread', '-Wall', '-Wextra', '-Werror', '-I', str(path), '-I', str(ROOT / 'src/include'), str(path / 'test.cpp'), '-o', str(path / 'test')]
            built = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
            self.assertEqual(built.returncode, 0, built.stderr)
            result = subprocess.run([str(path / 'test')], capture_output=True, text=True, timeout=5)
            if mutation:
                self.assertNotEqual(result.returncode, 0, result.stdout)
                self.assertIn('Assertion', result.stderr)
            else:
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn('ui-auth: PASS', result.stdout)
                print(result.stdout.strip())
    def test_actual_reader_and_binding(self):
        self.run_binding()
    def test_dr_arena_hook_routes_ui_auth_without_the_census(self):
        # #2235: the hook lives outside the block the fixture compiles, so its routing is
        # pinned on the source: ONE flag on the hot exit, UI-AUTH called on the census-off
        # path for the same arena band, and the flag set from both arm branches.
        src = (ROOT / 'src/kpx_cpu/src/cpu/ppc/ppc-cpu-observers.cpp').read_text()
        hook = src[src.index('void ns_vm_selector_census_observe('):]
        hook = hook[:hook.index('const bool published = ns_m18_vm_shadow_active_flag != 0;')]
        self.assertIn('if (__builtin_expect(!s_dr_arena_hook_armed, true)) return;', hook)
        off = hook[hook.index('if (s_vm_sel_census_state != 1) {'):]
        self.assertIn('if (bpc >= 0x68000000u && bpc < 0x68100000u) ns_ui_auth_observe(r);', off)
        self.assertLess(off.index('ns_ui_auth_observe(r)'), off.index('return;'))
        arm = src[src.index('void ns_vm_selector_census_arm(void)'):]
        arm = arm[:arm.index('void ns_vm_selector_census_observe(')]
        self.assertIn('s_dr_arena_hook_armed = (s_ui_auth_state == 1);', arm)
        self.assertIn('s_dr_arena_hook_armed = 1;', arm)
        self.assertNotIn('UNARMABLE needs NS_VM_SELECTOR_CENSUS', src[src.index('static void ns_ui_auth_arm(void)'):][:900])
    @unittest.skipUnless(platform.system() == 'Darwin', 'Darwin host-copy API; portable binding fixtures still run')
    def test_actual_darwin_copy(self):
        source = (ROOT / 'src/kpx_cpu/src/cpu/ppc/ppc-cpu-observers.cpp').read_text()
        start = source.index('static int ns_ui_auth_copy(')
        body = source[start:source.index('static NsUiView ns_ui_auth_view', start)]
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)
            (path / 'copy.cpp').write_text('#include <mach/mach.h>\n#include <mach/mach_vm.h>\n#include <stdint.h>\n#include <cassert>\n' + body +
                '\nint main(){unsigned char in[4]={1,2,3,4},out[4]={};assert(ns_ui_auth_copy(0,(uintptr_t)in,out,4));assert(out[3]==4);assert(!ns_ui_auth_copy(0,1,out,4));}\n')
            built = subprocess.run(['c++', '-std=c++11', str(path / 'copy.cpp'), '-o', str(path / 'copy')], capture_output=True, text=True, timeout=120)
            self.assertEqual(built.returncode, 0, built.stderr)
            result = subprocess.run([str(path / 'copy')], capture_output=True, text=True, timeout=30)
            self.assertEqual(result.returncode, 0, result.stderr)
    def test_claim_mutations(self):
        for mutation in [
            ('header', 'if(!v.emu || !n || n>sizeof(b.bytes))', 'if(!n || n>sizeof(b.bytes))'),
            ('header', 'if(d!=domain || next!=host+i)', 'if(false && (d!=domain || next!=host+i))'),
            ('header', 'if(!copy(opaque,host,b.bytes,n))', 'if(false && !copy(opaque,host,b.bytes,n))'),
            ('header', '!memcmp(r.emu.bytes,r.primary.bytes,256)', 'true'),
            ('body', 'copied==n;', 'copied<=n;'),
            ('body', 'p.countdown=4096;', 'p.countdown=1;'),
            ('body', 'const NsUiData *d=&s_ui_auth_snapshot.value;', 'const NsUiData *d=&s_ui_auth;'),
            # #2927 C4 stage 3b: the service point never publishes / never samples / ignores the owner
            ('body', 'this serve */\n    ns_ui_auth_snapshot_poll();', 'this serve */'),
            ('body', 'first_band,80000000ULL);', 'first_band,80000000ULL)*0;'),
            ('body', '    if(!pthread_equal(pthread_self(),s_ui_auth_owner))return;\n    ++s_ui_auth.service_served;', '    ++s_ui_auth.service_served;'),
        ]:
            with self.subTest(mutation=mutation): self.run_binding(mutation)
if __name__ == '__main__': unittest.main()
