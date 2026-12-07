# SPDX-License-Identifier: MIT
"""Synthetic controls only; never invokes QEMU."""
import hashlib
import json
import struct
import os
import pathlib
import shlex
import shutil
import subprocess
import tempfile
import unittest
import fixture
import check
RUN='123456789abcdef0123456789abcdef0'
def output(events):
    return ''.join(check.PREFIX+json.dumps({'run':RUN,'seq':i,'kind':k,'pc':pc,'value':v})+'\n' for i,(k,pc,v) in enumerate(events,1))
def good(layout):
    translations=[]
    for pc,words in check.blocks(layout).items():
        translations.append(('translation',pc,len(words)))
        translations += [('word',p,w) for p,w in words]
    return translations+check.expected(layout)+[('end','00000000',0)]
class Offline(unittest.TestCase):
    def test_fixture_words(self):
        for layout in ('combined','split'):
            a=fixture.build(layout); self.assertEqual(len(a),1024*1024)
            for _,words in check.blocks(layout).items():
                for address,word in words:
                    self.assertEqual(struct.unpack_from('>I',a,int(address,16)-fixture.BASE)[0],word)
            self.assertEqual(hashlib.sha256(a).digest(),hashlib.sha256(fixture.build(layout)).digest())
    def test_two_synthetic_layouts(self):
        for layout in ('combined','split'):
            with self.subTest(layout=layout):
                self.assertEqual(check.check(output(good(layout)),RUN,layout)['same_run_custody'],'external-unmeasured')
    def test_missing_extra_reorder_and_shape_refuse(self):
        for layout in ('combined','split'):
            e=good(layout); n=next(i for i,r in enumerate(e) if r[0]=='negative-witness')
            for name,trial in [('missing',e[:n]+e[n+1:]), ('negative-fired',e[:n+1]+[e[n]]+e[n+1:]),
                               ('reorder',e[:n]+[e[n+1],e[n]]+e[n+2:]), ('wrong-word',e[:1]+[('word',check.FIRST,0)]+e[2:]),
                               ('bad-pc',e[:1]+[('word','fff00184',0x60000000)]+e[2:]), ('bad-count',[('translation',check.FIRST,1)]+e[1:]),
                               ('early',e[:-1]), ('wrong-run',e)]:
                with self.subTest(layout=layout,name=name),self.assertRaises(ValueError):
                    check.check(output(trial),'0'*32 if name=='wrong-run' else RUN,layout)
    def test_duplicate_key_refuses(self):
        with self.assertRaises(ValueError): check.check(check.PREFIX+'{"run":"a","run":"b"}\n',RUN,'split')
class RegistrationMutants(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.here=pathlib.Path(__file__).resolve().parent
        cls.cc=shutil.which('cc'); cls.pkg=shutil.which('pkg-config')
        cls.include=next((pathlib.Path(x) for x in [os.environ.get('QEMU_PLUGIN_INCLUDE',''),'/opt/homebrew/include','/usr/local/include','/usr/include'] if x and (pathlib.Path(x)/'qemu-plugin.h').is_file()),None)
        if not (cls.cc and cls.pkg and cls.include): raise unittest.SkipTest('UNMEASURED: QEMU headers or compiler unavailable')
        result=subprocess.run([cls.pkg,'--cflags','--libs','glib-2.0'],text=True,capture_output=True)
        if result.returncode: raise unittest.SkipTest('UNMEASURED: GLib flags unavailable')
        cls.flags=shlex.split(result.stdout)
    def build_run(self, replacement, layout):
        with tempfile.TemporaryDirectory() as path:
            d=pathlib.Path(path); source=(self.here/'probe.c').read_text()
            if replacement:
                old,new=replacement; self.assertEqual(source.count(old),1);source=source.replace(old,new)
            (d/'probe.c').write_text(source);(d/'harness.c').write_bytes((self.here/'harness.c').read_bytes())
            exe=d/'harness'; subprocess.run([self.cc,'-std=c11','-Wall','-Wextra','-Werror','-I'+str(self.include),str(d/'harness.c'),'-o',str(exe),*self.flags],check=True,capture_output=True)
            return subprocess.check_output([str(exe),layout],text=True)
    def test_real_registration_shapes_and_mutants(self):
        registered='insn_conditional(i,pc,4);insn_unconditional(i,pc,2);insn_unconditional(i,pc,0);'
        first='if(pc==FIRST) {\n            /* This positive is the TB-to-instruction observation; no instruction\n             * callback sets the flag before it. */\n            insn_conditional(i,pc,3);insn_unconditional(i,pc,2);insn_unconditional(i,pc,0);'
        mutants=[(registered,'insn_unconditional(i,pc,2);insn_unconditional(i,pc,0);'),
                 (registered,'insn_unconditional(i,pc,2);insn_conditional(i,pc,4);insn_unconditional(i,pc,0);'),
                 (first,first.replace('insn_conditional(i,pc,3);','')),
                 ('((start<<4)|1u)', '((start<<4)|2u)')]
        for layout in ('split','combined'):
            check.check(self.build_run(None,layout),RUN,layout)
            for mutant in mutants:
                with self.subTest(layout=layout,mutant=mutant),self.assertRaises(ValueError):
                    check.check(self.build_run(mutant,layout),RUN,layout)
if __name__=='__main__': unittest.main()
