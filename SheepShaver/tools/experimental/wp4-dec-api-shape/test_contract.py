# SPDX-License-Identifier: MIT
"""Offline real-install extraction and destructive replay controls. Never launch QEMU."""
import gzip,hashlib,importlib.util,json,os,shlex,shutil,subprocess,sys,tempfile,unittest
from unittest.mock import patch
from pathlib import Path
P=Path(__file__).resolve().parent
# A synthetic registration repository, set through NS_ADMISSION_REPO for every
# portable control so the result never depends on which repository this
# checkout's origin names (private archive, public repo or a CI clone).
REPO='example-owner/example-archive'
def clean_subprocess_environment():
    prefixes=('NS_BOOT_','NS_HOST_','NS_GATES_','NS_LOADGATE_','NS_MEASUREMENT_',
              '_NS_BOOT_','QEMU_','GIT_','DYLD_','LD_')
    exact={'PYTHONPATH','PYTHONHOME','BASH_ENV','ENV'}
    return {k:v for k,v in os.environ.items() if k not in exact and not k.startswith(prefixes)}

def python_subprocess(args, env, **kwargs):
    # setup-python on Linux may need LD_LIBRARY_PATH merely to start. Keep it
    # only in the loader environment, then remove it before the tested code
    # runs; live admission must still reject inherited loader overrides.
    loader=os.environ.get('LD_LIBRARY_PATH') if sys.platform.startswith('linux') else None
    if not loader:
        return subprocess.run([sys.executable,*args],env=env,**kwargs)
    flags=[]
    while args and args[0] in ('-I','-S','-B'):
        flags.append(args[0]);args=args[1:]
    trampoline=('import os,runpy,sys; os.environ.pop("LD_LIBRARY_PATH",None); '
                'sys.argv=sys.argv[1:]; '
                'exec(sys.argv.pop(1),{"__name__":"__main__"}) if sys.argv[0]=="-c" '
                'else runpy.run_path(sys.argv[0],run_name="__main__")')
    return subprocess.run([sys.executable,*flags,'-c',trampoline,*args],
                          env={**env,'LD_LIBRARY_PATH':loader},**kwargs)

class LoaderEnvironmentControl(unittest.TestCase):
    def test_loader_path_is_removed_before_tested_code(self):
        loader=os.environ.get('LD_LIBRARY_PATH','/nonexistent-loader-control')
        with patch.object(sys,'platform','linux'), patch.dict(os.environ,{'LD_LIBRARY_PATH':loader}):
            result=python_subprocess(['-I','-S','-c',
                'import os,sys;print("LD_LIBRARY_PATH" in os.environ,sys.argv[1])','argument'],
                env=clean_subprocess_environment(),capture_output=True,text=True,check=True)
        self.assertEqual(result.stdout.strip(),'False argument')

@unittest.skipUnless(Path("/opt/homebrew/include/qemu-plugin.h").exists() and shutil.which("cc") and shutil.which("pkg-config"),"installed QEMU header/toolchain unavailable")
class InstallContract(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp=tempfile.TemporaryDirectory();cls.work=Path(cls.tmp.name)
        source=(P/'probe.c').read_text();body=source[source.index('QEMU_PLUGIN_EXPORT int qemu_plugin_install('):]
        harness=r'''
#include <qemu-plugin.h>
#include <glib.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
static int fd=-1,registrations,emissions;static char run[33];static GChecksum *sum;static GByteArray *bytes;
static void emit(const char *kind,const char *format,...){(void)kind;(void)format;emissions++;}
static void init(qemu_plugin_id_t id,unsigned cpu){(void)id;(void)cpu;}
static void translate(qemu_plugin_id_t id,struct qemu_plugin_tb *tb){(void)id;(void)tb;}
static void discon(qemu_plugin_id_t id,unsigned cpu,enum qemu_plugin_discon_type t,uint64_t a,uint64_t b){(void)id;(void)cpu;(void)t;(void)a;(void)b;}
static void end(qemu_plugin_id_t id,void *d){(void)id;(void)d;}
void qemu_plugin_register_vcpu_init_cb(qemu_plugin_id_t id,qemu_plugin_vcpu_simple_cb_t cb){(void)id;(void)cb;registrations++;}
void qemu_plugin_register_vcpu_tb_trans_cb(qemu_plugin_id_t id,qemu_plugin_vcpu_tb_trans_cb_t cb){(void)id;(void)cb;registrations++;}
void qemu_plugin_register_vcpu_discon_cb(qemu_plugin_id_t id,enum qemu_plugin_discon_type t,qemu_plugin_vcpu_discon_cb_t cb){(void)id;(void)t;(void)cb;registrations++;}
void qemu_plugin_register_atexit_cb(qemu_plugin_id_t id,qemu_plugin_udata_cb_t cb,void *d){(void)id;(void)cb;(void)d;registrations++;}
'''+body+r'''
int main(int argc,char **argv){qemu_info_t info={.target_name="ppc",.system_emulation=true,.system={.smp_vcpus=1,.max_vcpus=1}};int rc=qemu_plugin_install(1,&info,argc-1,argv+1);if(fd>=0)close(fd);printf("%d %d %d\n",rc,registrations,emissions);return 0;}
'''
        (cls.work/'install.c').write_text(harness)
        cmd=['cc','-std=c11','-Wall','-Wextra','-Werror','-I/opt/homebrew/include',str(cls.work/'install.c'),*shlex.split(subprocess.check_output(['pkg-config','--cflags','--libs','glib-2.0'],text=True)),'-o',str(cls.work/'install')]
        subprocess.run(cmd,check=True,capture_output=True)
    @classmethod
    def tearDownClass(cls):cls.tmp.cleanup()
    def invoke(self,args):
        return subprocess.check_output([str(self.work/'install'),*args],text=True).strip()
    def test_actual_install_requires_keyed_qemu_options(self):
        with tempfile.TemporaryDirectory() as t:
            dest=Path(t)/'result'
            self.assertEqual(self.invoke([f'result={dest}','run='+'1'*32]),'0 4 1')
            self.assertTrue(dest.exists())
            self.assertEqual(self.invoke([f'result={dest}','run='+'1'*32]),'-1 0 0')
    def test_consumed_boolean_option_failure_cannot_recur(self):
        with tempfile.TemporaryDirectory() as t:
            p=Path(t)/'result'
            for args in [[str(p)+'=on','1'*32+'=on'],[str(p),'1'*32],[f'result={p}','run='+'1'*31],[f'result={p}','run='+'z'*32],[f'result={p}','run='+'1'*32+'=on'],['result=','run='+'1'*32],[f'result={p}',f'result={p}'],['unknown=x','run='+'1'*32],[f'result={p}'],[f'result={p}','run='+'1'*32,'unknown=x'],['run='+'1'*32,f'result={p}'],['run='+'1'*32,'run='+'1'*32]]:
                with self.subTest(args=args):self.assertEqual(self.invoke(args),'-1 0 0');self.assertFalse(p.exists())
    def test_runner_uses_exact_keyed_contract(self):
        # Evaluate the actual command function without importing an executable
        # runner or consuming a latch. This binds both sides of the failed seam.
        text=(P/'runner.py').read_text();body=text[text.index('def cell_command('):text.index('def admission(')]
        ns={'P':Path('/packet'),'CONFIG':{'qemu':'/actual/qemu'}};exec(body,ns)
        cmd=ns['cell_command']({'id':'A','run':'1'*32})
        self.assertEqual(cmd[-1],'/packet/probe.dylib,result=/packet/runs/A/producer.jsonl,run='+'1'*32)

class ReplayMutants(unittest.TestCase):
    @unittest.skipUnless(os.environ.get('NS_DEC_API_RAW'),'actual successful API trace not supplied; no synthetic runtime proof')
    def test_omission_reorder_corruption_and_truncation(self):
        spec=importlib.util.spec_from_file_location("dec_api_shape_checker",P/"check.py")
        module=importlib.util.module_from_spec(spec);spec.loader.exec_module(module);check=module.check
        packet=Path(os.environ['NS_DEC_API_RAW']);cell=json.loads((packet/'matrix.json').read_text())['cells'][0]['id'];text=(packet/'runs'/cell/'producer.jsonl').read_text();layout=json.loads((packet/'layout.json').read_text());run=json.loads((packet/'matrix.json').read_text())['cells'][0]['run']
        check(text,layout,run)
        original=[json.loads(x) for x in text.splitlines()]
        def seal(rows):
            for i,r in enumerate(rows):r['seq']=i+1
            rows[-1]['prior_rows']=len(rows)-1
            prefix=''.join(json.dumps(r,separators=(',',':'))+'\n' for r in rows[:-1]);rows[-1]['sha256_prior']=hashlib.sha256(prefix.encode()).hexdigest()
            return prefix+json.dumps(rows[-1],separators=(',',':'))+'\n'
        for index,row in enumerate(original[:-1]):
            rows=json.loads(json.dumps(original));del rows[index]
            with self.subTest(omit=index),self.assertRaises((ValueError,KeyError)):check(seal(rows),layout,run)
        indices=[i for i,r in enumerate(original) if r['kind']=='memory']
        for index in indices:
            for field,value in [('u32',0),('latch_r1','00000000'),('pa','0000000000000000'),('word','60000000'),('ordinal',0),('store',not original[index]['store'])]:
                rows=json.loads(json.dumps(original));rows[index][field]=value
                with self.subTest(corrupt=(index,field)),self.assertRaises(ValueError):check(seal(rows),layout,run)
        for i in range(46,len(original)-2):
            rows=json.loads(json.dumps(original));rows[i],rows[i+1]=rows[i+1],rows[i]
            with self.subTest(reorder=i),self.assertRaises((ValueError,KeyError)):check(seal(rows),layout,run)
        for i in range(1,len(original)):
            with self.subTest(truncate=i),self.assertRaises((ValueError,KeyError)):check('\n'.join(text.splitlines()[:i])+'\n',layout,run)
@unittest.skipUnless(Path("/opt/homebrew/include/qemu-plugin.h").exists() and shutil.which("cc") and shutil.which("pkg-config"),"installed QEMU header/toolchain unavailable")
class ProductionBankControls(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp=tempfile.TemporaryDirectory();cls.work=Path(cls.tmp.name)
        def load(name):
            spec=importlib.util.spec_from_file_location('api_bank_'+name,P/(name+'.py'));m=importlib.util.module_from_spec(spec);spec.loader.exec_module(m);return m
        cls.layout=load('make_fixture').build(cls.work);cls.check=staticmethod(load('check').check)
        cmd=['cc','-std=c11','-O2','-Wall','-Wextra','-Werror','-I/opt/homebrew/include',str(P/'producer_harness.c'),*shlex.split(subprocess.check_output(['pkg-config','--cflags','--libs','glib-2.0'],text=True)),'-o',str(cls.work/'producer')]
        subprocess.run(cmd,check=True,capture_output=True)
    @classmethod
    def tearDownClass(cls):cls.tmp.cleanup()
    def produce(self,mode):
        target=self.work/(mode+'.jsonl');subprocess.run([str(self.work/'producer'),mode,str(self.work/'fixture.rom'),str(target)],check=True,capture_output=True)
        return target.read_text()
    def facts(self,mode):return self.check(self.produce(mode),self.layout,'1'*32)
    def test_translation_cap_stops_registration(self):
        text=self.produce('translation-cap')
        self.assertIn('"reason":"translation-cap"',text)
        with self.assertRaises((ValueError,KeyError)):
            self.check(text,self.layout,'1'*32)
    def test_guest_readback_words_have_independent_spr_decode(self):
        for site,rt,spr in [('mflr',20,8),('mfctr',21,9),('mfxer',22,1)]:
            word=self.layout['words'][str(self.layout['sites'][site])]
            self.assertEqual((word>>26,(word>>1)&1023,(word>>21)&31,((word>>16)&31)|(((word>>11)&31)<<5)),(31,339,rt,spr))
    def test_actual_producer_first_last_and_multiple_aliases(self):
        for mode,counts in [('normal',1),('reverse',1),('multiple',2)]:
            with self.subTest(mode=mode):
                r=self.facts(mode);self.assertTrue(r['genuine_guest_readback']);self.assertEqual(r['pre_boundaries'],32)
                for name in ['lr','ctr','xer']:self.assertEqual(len(r['alias_fidelity'][name]['matching_at_all_three']),counts)
                # Unrelated timer descriptors are enumerated but a read would
                # abort the actual callback harness. No arbitrary SPR probe.
                self.assertEqual([x['name'] for x in r['inventory']][-2:],['dec','tbl'])
    def test_absent_none_long_and_false_reads_never_claim_fidelity(self):
        for mode in ['absent','none','long','false-read']:
            with self.subTest(mode=mode):
                r=self.facts(mode);self.assertEqual(r['alias_fidelity']['lr']['matching_at_all_three'],[])
                if mode in ['absent','none']:
                    self.assertTrue(all(not x['matching_at_all_three'] for x in r['alias_fidelity'].values()))
    def test_real_producer_omission_feature_and_wrong_guest_readback_refuse(self):
        for mode in ['omit-alias','feature','wrong-readback','omit-pre']:
            with self.subTest(mode=mode),self.assertRaises((ValueError,KeyError)):self.facts(mode)
    def test_actual_raw_bytes_and_alias_custody_mutants(self):
        text=self.produce('mutations');rows=[json.loads(x) for x in text.splitlines()]
        def seal(items):
            for i,r in enumerate(items):r['seq']=i+1
            items[-1]['prior_rows']=len(items)-1;prefix=''.join(json.dumps(x,separators=(',',':'))+'\n' for x in items[:-1]);items[-1]['sha256_prior']=hashlib.sha256(prefix.encode()).hexdigest()
            return prefix+json.dumps(items[-1],separators=(',',':'))+'\n'
        readback=next(i for i,r in enumerate(rows) if r['kind']=='pre' and int(r['callback_pc'],16)==self.layout['sites']['readback'])
        for field,new in [('feature','forged'),('descriptor',999),('len',8),('raw_be','00000000')]:
            changed=json.loads(json.dumps(rows));changed[readback]['aliases']['lr']['all'][0][field]=new
            with self.subTest(field=field),self.assertRaises((ValueError,KeyError)):self.check(seal(changed),self.layout,'1'*32)
        for field in ['aliases','bank','word']:
            changed=json.loads(json.dumps(rows));del changed[readback][field]
            with self.subTest(omit=field),self.assertRaises((ValueError,KeyError)):self.check(seal(changed),self.layout,'1'*32)
        for i in range(1,len(rows)):
            with self.subTest(truncate=i),self.assertRaises((ValueError,KeyError)):self.check('\n'.join(text.splitlines()[:i])+'\n',self.layout,'1'*32)


class PortableControls(unittest.TestCase):
    """Always-run controls; these are synthetic and do not prove QEMU behavior."""
    @classmethod
    def setUpClass(cls):
        def load(name):
            spec=importlib.util.spec_from_file_location('portable_api_'+name,P/(name+'.py'))
            module=importlib.util.module_from_spec(spec);spec.loader.exec_module(module);return module
        cls.contract=load('admission_contract')
        cls.fixture=load('make_fixture')
        cls.checker=load('check')
        cls.lease=load('lease_custody')

    def setUp(self):
        env=patch.dict(os.environ,{'NS_ADMISSION_REPO':REPO})
        env.start();self.addCleanup(env.stop)

    def packet(self, root):
        root=Path(root); packet=root/'packet'; packet.mkdir()
        for name in self.contract.REQUIRED - {'matrix.json'}:
            (packet/name).write_bytes(('synthetic '+name).encode())
        filehash=self.contract.digest(packet/'probe.dylib')
        config={'inputs':{'probe.dylib':filehash},'cells':[{'id':'C','run':'1'*32}]}
        (packet/'matrix.json').write_text(json.dumps(config))
        manifest={p.name:self.contract.digest(p) for p in packet.iterdir()}
        (packet/'artifact-sha256.json').write_text(json.dumps(manifest))
        identity=self.contract.digest(packet/'artifact-sha256.json')
        review=root/'review.json';review.write_text(json.dumps({'verdict':'APPROVED_INDEPENDENT',
            'input_manifest_sha256':identity,'run':'1'*32,'completed_utc':'2026-11-23T21:00:00Z'}))
        release={'status':'AUTHORIZED','authorized_executions':1,'packet_path':str(packet.resolve()),'input_manifest_sha256':identity,
            'run':'1'*32,'cell':'C','public_registration_url':'https://github.com/'+REPO+'/issues/3256#issuecomment-123',
            'review_path':str(review),'review_sha256':self.contract.digest(review)}
        (packet/'root-release.json').write_text(json.dumps(release))
        return packet,identity,review,release

    def reviewed_packet(self, tmp):
        # Synthetic local review fixtures; no external registration or guest.
        packet,_,review_path,release=self.packet(tmp)
        for name in ('runner.py','admission_contract.py','check.py','load_contract.py',
                     'pid_identity.py','lease_custody.py','guard.py'):
            shutil.copyfile(P/name,packet/name)
        root=P.parents[3]
        head=subprocess.check_output(['/usr/bin/git','-C',str(root),'rev-parse','HEAD'],text=True).strip()
        cfg=json.loads((packet/'matrix.json').read_text())
        cfg.update(source_root=str(root),helper_source_head=head,operator_identity='/root/operator',qemu='/synthetic/qemu',qemu_sha256='b'*64)
        cfg['inputs']['fixture.rom']=self.contract.digest(packet/'fixture.rom')
        (packet/'matrix.json').write_text(json.dumps(cfg))
        return self.seal_reviewed(packet,review_path,release)

    def seal_reviewed(self,packet,review_path,release):
        # Resealing here is confined to a test fixture; a real reviewed packet
        # requires a fresh independent report and registration after any change.
        manifest={p.name:self.contract.digest(p) for p in packet.iterdir()
                  if p.is_file() and p.name not in ('root-release.json','artifact-sha256.json','json.py','executed-sentinel')}
        (packet/'artifact-sha256.json').write_text(json.dumps(manifest))
        identity=self.contract.digest(packet/'artifact-sha256.json')
        report=review_path.parent/'review-report.json'
        reviewed_at='2026-11-23T21:00:00Z'
        report.write_text(json.dumps({'reviewer':'/root/reviewer','verdict':'APPROVED_INDEPENDENT',
                     'input_manifest_sha256':identity,'run':'1'*32,'completed_utc':reviewed_at}))
        review={'verdict':'APPROVED_INDEPENDENT','input_manifest_sha256':identity,
                'run':'1'*32,'reviewer':'/root/reviewer','completed_utc':reviewed_at,
                'report_path':str(report),'report_sha256':self.contract.digest(report)}
        review_path.write_text(json.dumps(review))
        release.update(input_manifest_sha256=identity,review_sha256=self.contract.digest(review_path))
        (packet/'root-release.json').write_text(json.dumps(release))
        return packet,identity,review_path,release

    def test_seal_and_explicit_review_controls(self):
        with tempfile.TemporaryDirectory() as tmp:
            packet,identity,review,release=self.packet(tmp)
            self.assertEqual(self.contract.verify(packet,identity)[0],identity)
            release['run']='2'*32;(packet/'root-release.json').write_text(json.dumps(release))
            with self.assertRaises(ValueError):self.contract.verify(packet,identity)
            release['run']='1'*32;(packet/'root-release.json').write_text(json.dumps(release))
            review.write_text('{}')
            with self.assertRaises(ValueError):self.contract.verify(packet,identity)

    def test_admission_rechecks_original_seal_and_bytes(self):
        with tempfile.TemporaryDirectory() as tmp:
            packet,identity,_,_=self.packet(tmp)
            (packet/'probe.c').write_text('changed')
            with self.assertRaises(ValueError):self.contract.verify(packet,identity)
            manifest=json.loads((packet/'artifact-sha256.json').read_text())
            manifest['probe.c']=self.contract.digest(packet/'probe.c')
            (packet/'artifact-sha256.json').write_text(json.dumps(manifest))
            with self.assertRaises(ValueError):self.contract.verify(packet,identity)

    def test_verified_source_ignores_stale_cache_and_stdlib_shadow(self):
        import py_compile
        with tempfile.TemporaryDirectory() as tmp:
            packet,_,review_path,release=self.reviewed_packet(tmp)
            sentinel=packet/'executed-sentinel';module=packet/'check.py'
            good=module.read_text();prefix=f"open({str(sentinel)!r},'w').write('bad')\n"
            self.assertGreater(len(good),len(prefix))
            bad=prefix+('#'*(len(good)-len(prefix)))
            module.write_text(bad);before=module.stat();py_compile.compile(str(module),doraise=True)
            module.write_text(good);os.utime(module,ns=(before.st_atime_ns,before.st_mtime_ns))
            env=dict(clean_subprocess_environment(),PYTHONDONTWRITEBYTECODE='1')
            python_subprocess(['-B','-c','import check'],cwd=packet,env=env,check=True)
            self.assertTrue(sentinel.exists());sentinel.unlink()
            (packet/'json.py').write_text(f"open({str(sentinel)!r},'w').write('shadow')\n")
            # The review and manifest still match the real tracked source; the
            # stale cache and unsealed shadow are deliberately not inputs.
            nonisolated=python_subprocess([str(packet/'runner.py'),'--registration-body',str(review_path)],
                                       cwd=packet,env=env,capture_output=True,text=True)
            self.assertNotEqual(nonisolated.returncode,0)
            self.assertIn('runner requires isolated python -I -S',nonisolated.stderr)
            self.assertFalse(sentinel.exists())
            isolated=python_subprocess(['-I','-S',str(packet/'runner.py'),'--registration-body',str(review_path)],
                                    cwd=packet,env=env,capture_output=True,text=True,check=True)
            self.assertIn('WP4-DEC-API-REGISTRATION-V1',isolated.stdout)
            self.assertFalse(sentinel.exists());self.assertFalse((packet/'runs').exists())

    def test_resealed_helper_never_executes_before_external_pin(self):
        with tempfile.TemporaryDirectory() as tmp:
            packet,_,review_path,release=self.reviewed_packet(tmp)
            sentinel=packet/'executed-sentinel';helper=packet/'check.py'
            helper.write_text(f"open({str(sentinel)!r},'w').write('forged')\n"+helper.read_text())
            manifest=json.loads((packet/'artifact-sha256.json').read_text())
            manifest['check.py']=self.contract.digest(helper)
            (packet/'artifact-sha256.json').write_text(json.dumps(manifest))
            env=dict(clean_subprocess_environment(),PYTHONDONTWRITEBYTECODE='1')
            plan=python_subprocess(['-I','-S',str(packet/'runner.py'),'--plan'],
                                env=env,capture_output=True,text=True,check=True)
            self.assertIn('PREPARED NOT LAUNCHED',plan.stdout);self.assertFalse(sentinel.exists())
            cmd=[sys.executable,'-I','-S',str(packet/'runner.py'),'--execute-once']
            result=python_subprocess(cmd[1:],env=env,capture_output=True,text=True)
            self.assertNotEqual(result.returncode,0);self.assertIn('bootstrap release pin refused',result.stderr)
            self.assertFalse(sentinel.exists())
            # Even a forged updated wrapper/report cannot change the pinned
            # checkout's Git object. The helper still must not execute.
            self.seal_reviewed(packet,review_path,release)
            result=python_subprocess(cmd[1:],env=env,capture_output=True,text=True)
            self.assertNotEqual(result.returncode,0);self.assertIn('bootstrap tracked source changed: check.py',result.stderr)
            self.assertFalse(sentinel.exists());self.assertFalse((packet/'runs').exists())

    def test_qmp_loader_uses_tracked_source_and_keeps_offline_guard(self):
        with tempfile.TemporaryDirectory() as tmp:
            packet,_,_,_=self.reviewed_packet(tmp)
            code=('import importlib.util,sys; '
                  's=importlib.util.spec_from_file_location("packet_runner",sys.argv[1]); '
                  'm=importlib.util.module_from_spec(s);s.loader.exec_module(m); '
                  'c=m.load_qmp_client(); '
                  'print(c.__name__,sys.modules["sse2e.offline_guard"].installed())')
            env=dict(clean_subprocess_environment(),NS_E2E_OFFLINE='1')
            result=python_subprocess(['-I','-S','-c',code,str(packet/'runner.py')],
                                  env=env,capture_output=True,text=True,check=True)
            self.assertEqual(result.stdout.strip(),'QmpClient True')
            self.assertFalse((packet/'runs').exists())

    def test_actual_runner_refuses_missing_release_before_latch(self):
        with tempfile.TemporaryDirectory() as tmp:
            packet,_,_,_=self.reviewed_packet(tmp)
            release=(packet/'root-release.json').read_bytes();(packet/'root-release.json').unlink()
            env=dict(clean_subprocess_environment(),PYTHONDONTWRITEBYTECODE='1')
            cmd=[sys.executable,'-I','-S',str(packet/'runner.py'),'--execute-once']
            completed=python_subprocess(cmd[1:],env=env,capture_output=True,text=True)
            self.assertNotEqual(completed.returncode,0);self.assertIn('root-release.json',completed.stderr)
            self.assertFalse((packet/'execute-once-latch.json').exists())
            (packet/'root-release.json').write_bytes(release)
            forged_env=dict(env,NS_BOOT_ADMITTED='shared')
            forged=python_subprocess(cmd[1:],env=forged_env,capture_output=True,text=True)
            self.assertNotEqual(forged.returncode,0);self.assertIn('unreviewed admission environment',forged.stderr)
            self.assertFalse((packet/'execute-once-latch.json').exists());self.assertFalse((packet/'runs').exists())

    def test_actual_admitted_runner_refuses_resealed_changed_matrix(self):
        with tempfile.TemporaryDirectory() as tmp:
            packet,identity,_,_=self.reviewed_packet(tmp)
            (packet/'execute-once-latch.json').write_text(json.dumps({'input_manifest_sha256':identity,
                'release_sha256':self.contract.digest(packet/'root-release.json')}))
            cfg=json.loads((packet/'matrix.json').read_text());cfg['cells'][0]['run']='2'*32
            (packet/'matrix.json').write_text(json.dumps(cfg))
            manifest=json.loads((packet/'artifact-sha256.json').read_text())
            manifest['matrix.json']=self.contract.digest(packet/'matrix.json')
            (packet/'artifact-sha256.json').write_text(json.dumps(manifest))
            env=dict(clean_subprocess_environment(),NS_BOOT_ADMITTED='shared',PYTHONDONTWRITEBYTECODE='1')
            completed=python_subprocess(['-I','-S',str(packet/'runner.py'),'--admitted'],
                                     env=env,capture_output=True,text=True)
            self.assertNotEqual(completed.returncode,0);self.assertIn('bootstrap release pin refused',completed.stderr)
            self.assertFalse((packet/'runs').exists())

    def test_registration_body_cli_binds_sealed_review_without_launch(self):
        with tempfile.TemporaryDirectory() as tmp:
            packet,identity,review_path,_=self.reviewed_packet(tmp)
            result=python_subprocess(['-I','-S',str(packet/'runner.py'),'--registration-body',str(review_path)],
                env=dict(clean_subprocess_environment(),PYTHONDONTWRITEBYTECODE='1'),capture_output=True,text=True,check=True)
            lines=result.stdout.splitlines();self.assertEqual(lines[0],'WP4-DEC-API-REGISTRATION-V1')
            self.assertEqual(json.loads(lines[1])['manifest_sha256'],identity)
            self.assertFalse((packet/'runs').exists());self.assertFalse((packet/'execute-once-latch.json').exists())

    def test_guard_reaps_only_its_fake_child(self):
        import time
        with tempfile.TemporaryDirectory() as tmp:
            out=Path(tmp);command=[sys.executable,'-c','import time; time.sleep(10)']
            guard=subprocess.Popen([sys.executable,str(P/'guard.py'),str(out),json.dumps(command)],
                stdin=subprocess.DEVNULL,stdout=subprocess.DEVNULL,stderr=subprocess.PIPE)
            try:
                deadline=time.monotonic()+5
                while not (out/'launch.json').exists() and time.monotonic()<deadline:
                    self.assertIsNone(guard.poll());time.sleep(.01)
                launch=json.loads((out/'launch.json').read_text())
                (out/'stop-request.json').write_text('{}')
                self.assertEqual(guard.wait(timeout=5),0)
                end=json.loads((out/'finalization.json').read_text())
                self.assertEqual(end['pid'],launch['pid']);self.assertTrue(end['reaped'])
                self.assertEqual(end['method'],'requested-TERM')
                self.assertEqual([x['action'] for x in end['watchdog_actions']],['TERM exact Popen child'])
            finally:
                if guard.poll() is None:
                    # Let the owning guardian reap its fake child, even on a
                    # failed assertion; terminating the guardian would orphan it.
                    if not (out/'stop-request.json').exists():
                        (out/'stop-request.json').write_text('{}')
                    guard.wait(timeout=22)
                if guard.stderr is not None:guard.stderr.close()

    def test_actual_runner_rechecks_registration_after_admission(self):
        # Exercise the real latch and post-admission flow with mocked admission;
        # the synthetic packet carries a real checkout source identity.
        with tempfile.TemporaryDirectory() as tmp:
            packet,identity,review_path,release=self.reviewed_packet(tmp)
            cfg=json.loads((packet/'matrix.json').read_text())
            def load(name):
                spec=importlib.util.spec_from_file_location('temporary_'+name,packet/(name+'.py'))
                module=importlib.util.module_from_spec(spec)
                with patch.object(sys,'dont_write_bytecode',True):spec.loader.exec_module(module)
                return module
            contract=load('admission_contract');checker=load('check');load_contract=load('load_contract')
            with patch.dict(sys.modules,{'admission_contract':contract,'check':checker,'load_contract':load_contract}):
                runner=load('runner')
                import inspect
                source=inspect.getsource(runner.run_cell)
                self.assertLess(source.index('precont_custody()'),source.index("client.execute('cont')"))
                with patch.object(runner,'CONFIG',dict(cfg,qemu='/packet/fake-qemu',qemu_sha256='f'*64)), \
                     patch.object(Path,'glob',side_effect=lambda pattern: iter(())):
                    with self.assertRaisesRegex(RuntimeError,'packet-selected QEMU'):
                        runner.source_preflight()
                # A real ignored host cache must refuse, independent of any
                # QEMU assertion; this control neither reads nor deletes it.
                with patch.object(Path,'glob',side_effect=lambda pattern: iter((Path('/synthetic/cache.pyc'),))):
                    with self.assertRaisesRegex(RuntimeError,'unsealed helper bytecode cache'):
                        runner.source_preflight()
                with patch.dict(os.environ,{'NS_BOOT_ADMITTED':'shared'},clear=True):
                    with self.assertRaisesRegex(RuntimeError,'unreviewed admission environment'):
                        runner.admission_environment(False)
                    runner.admission_environment(True)
                for key in ('NS_BOOT_LOCK_ROOT','NS_BOOT_SHARED_ROOT','NS_HOST_EXCLUSIVE_ROOT',
                            'NS_GATES_LOCK_ROOT','NS_LOADGATE_LOADAVG_CMD','PYTHONPATH','BASH_ENV','LD_LIBRARY_PATH'):
                    with self.subTest(key=key),patch.dict(os.environ,{key:'forged'},clear=True):
                        with self.assertRaisesRegex(RuntimeError,'unreviewed admission environment'):
                            runner.admission_environment(False)
                proof={'id':1,'body':'before admission'}
                claimant={'pid':os.getpid(),'start_token':123}
                lease={'run':'1'*32,'owner':'synthetic'}
                with patch.dict(os.environ,{'NS_ADMISSION_REPO':REPO},clear=True), \
                     patch.object(runner,'REGISTRY',Path(tmp)/'registry'), \
                     patch.object(runner,'source_preflight'), \
                     patch.object(runner,'require_isolated'), \
                     patch.object(runner,'claimant_identity',return_value=claimant), \
                     patch.object(runner,'registration_proof',return_value=proof), \
                     patch('sys.argv',['runner.py','--execute-once']), \
                     patch('subprocess.run',return_value=subprocess.CompletedProcess([],0)):
                    self.assertEqual(runner.main(),0)
                self.assertTrue((packet/'execute-once-latch.json').exists())
                self.assertFalse((packet/'runs').exists())
                # The target --execute-once resolved is bound in the latch and the token claim.
                target={'repo':REPO,'issue':3256}
                latch=json.loads((packet/'execute-once-latch.json').read_text())
                self.assertEqual(latch['registration_target'],target)
                claim=json.loads((Path(tmp)/'registry'/('1'*32+'.json')).read_text())
                self.assertEqual(claim['registration_target'],target)
                # The admitted re-exec runs under child_environment(), which drops
                # NS_ADMISSION_REPO; this checkout's origin names another repository.
                # It must use the recorded target, not refuse after the token is spent.
                self.assertNotIn('NS_ADMISSION_REPO',runner.child_environment())
                seen=[]
                def changed(manifest_hash,config,target_arg):
                    seen.append(target_arg);return {'id':1,'body':'changed'}
                with patch.object(runner,'REGISTRY',Path(tmp)/'registry'), \
                     patch.object(runner,'source_preflight'), \
                     patch.object(runner,'require_isolated'), \
                     patch.object(runner,'shared_lease',return_value=lease), \
                     patch.object(runner,'registration_proof',side_effect=changed), \
                     patch.object(runner,'run_cell',side_effect=AssertionError('must not launch')), \
                     patch.dict(os.environ,{'NS_BOOT_ADMITTED':'shared'},clear=True), \
                     patch('sys.argv',['runner.py','--admitted']):
                    with self.assertRaisesRegex(RuntimeError,'registration changed during admission'):
                        runner.main()
                self.assertEqual(seen,[target])
                self.assertFalse((packet/'runs').exists())
                # A latch whose recorded target was altered refuses before any proof read.
                original_latch=(packet/'execute-once-latch.json').read_text()
                for forged in ({**latch,'registration_target':{'repo':'other/repo','issue':3256}},
                               {k:v for k,v in latch.items() if k!='registration_target'}):
                    (packet/'execute-once-latch.json').write_text(json.dumps(forged))
                    with self.subTest(forged=forged.get('registration_target')), \
                         patch.object(runner,'REGISTRY',Path(tmp)/'registry'), \
                         patch.object(runner,'source_preflight'), \
                         patch.object(runner,'require_isolated'), \
                         patch.object(runner,'shared_lease',return_value=lease), \
                         patch.object(runner,'registration_proof',side_effect=AssertionError('must not fetch')), \
                         patch.dict(os.environ,{'NS_BOOT_ADMITTED':'shared'},clear=True), \
                         patch('sys.argv',['runner.py','--admitted']):
                        with self.assertRaises((RuntimeError,ValueError)):
                            runner.main()
                (packet/'execute-once-latch.json').write_text(original_latch)
                with patch.object(runner,'REGISTRY',Path(tmp)/'registry'), \
                     patch.object(runner,'source_preflight'), \
                     patch.object(runner,'shared_lease',return_value=lease), \
                     patch.object(runner,'registration_payload',return_value=proof['body']), \
                     patch.dict(os.environ,{},clear=True):
                    self.assertEqual(runner.precont_custody(),identity)
                    original=(packet/'check.py').read_bytes();(packet/'check.py').write_bytes(original+b'changed')
                    with self.assertRaisesRegex(ValueError,'sealed input changed'):
                        runner.precont_custody()
                    (packet/'check.py').write_bytes(original)

    def test_public_registration_checks_body_identity_and_review_order(self):
        # Synthetic GitHub API replies exercise the actual parser without
        # making a network request or claiming a registration happened.
        with tempfile.TemporaryDirectory() as tmp:
            packet,identity,review_path,release=self.packet(tmp)
            report=Path(tmp)/'review-report.json';report.write_text(json.dumps({'reviewer':'/root/reviewer','verdict':'APPROVED_INDEPENDENT','input_manifest_sha256':identity,'run':'1'*32,'completed_utc':'2026-11-23T21:00:00Z'}))
            review={'verdict':'APPROVED_INDEPENDENT','input_manifest_sha256':identity,
                    'run':'1'*32,'reviewer':'/root/reviewer','completed_utc':'2026-11-23T21:00:00Z',
                    'report_path':str(report),'report_sha256':self.contract.digest(report)}
            review_path.write_text(json.dumps(review));release['review_sha256']=self.contract.digest(review_path)
            gh=Path(tmp)/'trusted-gh';gh.write_text('synthetic executable');gh.chmod(0o755)
            fake_gh=Path(tmp)/'packet-selected-gh';fake_gh.write_text('malicious fake');fake_gh.chmod(0o755)
            cfg={'cells':[{'id':'C','run':'1'*32}],'operator_identity':'/root/operator',
                 'helper_source_head':'a'*40,'qemu_sha256':'b'*64,
                 'inputs':{'probe.dylib':'c'*64,'fixture.rom':'d'*64},
                 'gh':str(fake_gh),'gh_sha256':self.contract.digest(fake_gh)}
            body=self.contract.registration_payload(packet,cfg,release,identity)
            comment={'id':123,'html_url':release['public_registration_url'],
                'issue_url':'https://api.github.com/repos/'+REPO+'/issues/3256',
                'created_at':'2026-11-23T21:01:00Z','updated_at':'2026-11-23T21:01:00Z',
                'user':{'login':'operator'},'body':body}
            def call(response):
                def fake(args, **kwargs):
                    data={'login':'operator'} if args[-1]=='user' else response
                    return subprocess.CompletedProcess(args,0,stdout=json.dumps(data),stderr='')
                with patch.object(self.contract,'TRUSTED_GH',gh), \
                     patch.object(self.contract,'TRUSTED_GH_SHA256',self.contract.digest(gh)), \
                     patch('subprocess.run',side_effect=fake) as invoked:
                    value=self.contract.fetch_registration(cfg,release,body)
                    self.assertTrue(all(call.args[0][0]==str(gh) for call in invoked.call_args_list))
                    for call in invoked.call_args_list:
                        env=call.kwargs['env']
                        self.assertEqual(set(env),{'HOME','PATH','LC_ALL','GH_PROMPT_DISABLED'})
                        self.assertEqual(env['PATH'],'/usr/bin:/bin')
                    return value
            with patch.dict(os.environ,{'GH_HOST':'attacker.invalid','GH_CONFIG_DIR':'/attacker',
                                        'HTTPS_PROXY':'https://attacker.invalid','SSL_CERT_FILE':'/attacker/ca',
                                        'DYLD_INSERT_LIBRARIES':'/attacker/lib'}):
                self.assertEqual(call(comment)['id'],123)
            with patch.object(self.contract,'TRUSTED_GH',fake_gh), \
                 patch.object(self.contract,'TRUSTED_GH_SHA256','0'*64), \
                 patch('subprocess.run') as invoked:
                with self.assertRaisesRegex(ValueError,'trusted gh executable mismatch'):
                    self.contract.fetch_registration(cfg,release,body)
                invoked.assert_not_called()
            # A re-hashed receipt claiming approval cannot override the actual
            # independently authored report's HOLD verdict.
            held=json.loads(report.read_text());held['verdict']='HOLD';report.write_text(json.dumps(held))
            review['report_sha256']=self.contract.digest(report);review_path.write_text(json.dumps(review))
            release['review_sha256']=self.contract.digest(review_path)
            with self.assertRaisesRegex(ValueError,'report verdict'):
                self.contract.registration_payload(packet,cfg,release,identity)
            duplicated=json.dumps(held).replace('"verdict": "HOLD"',
                '"verdict": "HOLD", "verdict": "APPROVED_INDEPENDENT"')
            report.write_text(duplicated);review['report_sha256']=self.contract.digest(report)
            review_path.write_text(json.dumps(review));release['review_sha256']=self.contract.digest(review_path)
            with self.assertRaisesRegex(ValueError,'duplicate JSON key'):
                self.contract.registration_payload(packet,cfg,release,identity)
            held['verdict']='APPROVED_INDEPENDENT';report.write_text(json.dumps(held))
            review['report_sha256']=self.contract.digest(report);review_path.write_text(json.dumps(review))
            release['review_sha256']=self.contract.digest(review_path)
            body=self.contract.registration_payload(packet,cfg,release,identity);comment['body']=body
            for changes in ({'body':body+'x'}, {'issue_url':'https://api.github.com/wrong'},
                            {'updated_at':'2026-11-23T21:02:00Z'},
                            {'created_at':'2026-11-23T20:59:00Z','updated_at':'2026-11-23T20:59:00Z'},
                            {'user':{'login':'other'}}):
                with self.subTest(changes=changes),self.assertRaises(ValueError):call(dict(comment,**changes))
            review['reviewer']=cfg['operator_identity'];review_path.write_text(json.dumps(review))
            with self.assertRaises(ValueError):self.contract.registration_payload(packet,cfg,release,identity)

    def test_registration_repository_comes_from_env_or_origin_never_a_constant(self):
        self.assertEqual(self.contract.registration_repo(),REPO)
        with patch.dict(os.environ,{'NS_ADMISSION_REPO':'not a repo'}):
            with self.assertRaisesRegex(ValueError,'NS_ADMISSION_REPO=.*not a GitHub owner/name'):
                self.contract.registration_repo()
        with tempfile.TemporaryDirectory() as tmp, patch.dict(os.environ,{},clear=True):
            git=lambda *args:subprocess.run(['/usr/bin/git','-C',tmp,*args],check=True,capture_output=True)
            git('init','-q')
            with self.assertRaisesRegex(ValueError,'registration repository unknown: .*set NS_ADMISSION_REPO'):
                self.contract.registration_repo(tmp)
            git('remote','add','origin','https://gitlab.example/owner/name.git')
            with self.assertRaisesRegex(ValueError,'no GitHub origin remote .origin=https://gitlab'):
                self.contract.registration_repo(tmp)
            for url in ('https://github.com/owner-a/repo.b.git','git@github.com:owner-a/repo.b.git',
                        'ssh://git@github.com/owner-a/repo.b','https://github.com/owner-a/repo.b/'):
                with self.subTest(url=url):
                    git('remote','set-url','origin',url)
                    self.assertEqual(self.contract.registration_repo(tmp),'owner-a/repo.b')
            self.assertTrue(self.contract.registration_url('owner-a/repo.b').fullmatch(
                'https://github.com/owner-a/repo.b/issues/3256#issuecomment-9'))
            self.assertIsNone(self.contract.registration_url('owner-a/repo.b').fullmatch(
                'https://github.com/owner-a/repoxb/issues/3256#issuecomment-9'))

    def test_issue_number_is_configurable_and_validated(self):
        self.assertEqual(self.contract.registration_target(),{'repo':REPO,'issue':3256})
        with patch.dict(os.environ,{'NS_ADMISSION_ISSUE':'42'}):
            self.assertEqual(self.contract.registration_target(),{'repo':REPO,'issue':42})
            with tempfile.TemporaryDirectory() as tmp:
                packet,_,_,_=self.packet(tmp)
                with self.assertRaisesRegex(ValueError,'expected a comment on '+REPO+' issue 42'):
                    self.contract.verify(packet)
        for bad in ('0','-1','abc','3256x'):
            with self.subTest(bad=bad),patch.dict(os.environ,{'NS_ADMISSION_ISSUE':bad}):
                with self.assertRaisesRegex(ValueError,'NS_ADMISSION_ISSUE=.*not a positive issue number'):
                    self.contract.registration_issue()
        for bad in (None,{'repo':REPO},{'repo':'bad repo','issue':1},{'repo':REPO,'issue':'1'},
                    {'repo':REPO,'issue':0},{'repo':REPO,'issue':1,'extra':1}):
            with self.subTest(target=bad),self.assertRaisesRegex(ValueError,'recorded registration target invalid'):
                self.contract.checked_target(bad)

    def test_malformed_target_never_spends_the_token(self):
        with tempfile.TemporaryDirectory() as tmp:
            root=Path(tmp)/'registry'
            with self.assertRaisesRegex(ValueError,'recorded registration target invalid'):
                self.contract.claim_token(root,'2'*32,Path(tmp),'a'*64,{'repo':'x'})
            self.assertFalse((root/('2'*32+'.json')).exists())
            self.contract.claim_token(root,'2'*32,Path(tmp),'a'*64,{'repo':REPO,'issue':3256})
            record=json.loads((root/('2'*32+'.json')).read_text())
            self.assertEqual(record['registration_target'],{'repo':REPO,'issue':3256})

    def test_registration_for_another_repository_is_refused(self):
        with tempfile.TemporaryDirectory() as tmp:
            packet,identity,review_path,release=self.packet(tmp)
            self.contract.verify(packet)
            with patch.dict(os.environ,{'NS_ADMISSION_REPO':'someone-else/fork'}):
                with self.assertRaisesRegex(ValueError,'issue registration required .expected a comment on someone-else/fork'):
                    self.contract.verify(packet)

    def test_unreachable_or_unauthorised_api_refuses_with_a_clear_message(self):
        with tempfile.TemporaryDirectory() as tmp:
            gh=Path(tmp)/'trusted-gh';gh.write_text('synthetic executable');gh.chmod(0o755)
            release={'public_registration_url':'https://github.com/'+REPO+'/issues/3256#issuecomment-123'}
            failures=(subprocess.CalledProcessError(1,['gh'],output='',stderr='gh: Not Found (HTTP 404)\n'),
                      subprocess.CalledProcessError(4,['gh'],output='',stderr=''),
                      subprocess.TimeoutExpired(['gh'],15),
                      OSError('network is unreachable'))
            for failure,detail in zip(failures,('HTTP 404','exit 4','timed out','network is unreachable')):
                with self.subTest(detail=detail), \
                     patch.object(self.contract,'TRUSTED_GH',gh), \
                     patch.object(self.contract,'TRUSTED_GH_SHA256',self.contract.digest(gh)), \
                     patch('subprocess.run',side_effect=failure):
                    with self.assertRaisesRegex(ValueError,'registration check unavailable: GitHub API '
                            'repos/'+REPO+'/issues/comments/123 for '+REPO+' is unreachable or unauthorised '
                            r'\(.*'+detail+r'.*\).*gh auth status.*NS_ADMISSION_REPO.*Admission refused'):
                        self.contract.fetch_registration({},release,'body')
            with patch.object(self.contract,'TRUSTED_GH',gh), \
                 patch.object(self.contract,'TRUSTED_GH_SHA256',self.contract.digest(gh)), \
                 patch('subprocess.run',return_value=subprocess.CompletedProcess([],0,stdout='<html>',stderr='')):
                with self.assertRaisesRegex(ValueError,'reply was not JSON'):
                    self.contract.fetch_registration({},release,'body')

    def test_single_host_token_claim_is_atomic_and_never_reused(self):
        from concurrent.futures import ThreadPoolExecutor
        with tempfile.TemporaryDirectory() as tmp:
            registry=Path(tmp)/'registry';packet=Path(tmp)/'packet';packet.mkdir()
            def attempt(_):
                try:self.contract.claim_token(registry,'1'*32,packet,'f'*64);return True
                except FileExistsError:return False
            with ThreadPoolExecutor(max_workers=4) as pool:
                self.assertEqual(sum(pool.map(attempt,range(4))),1)
            with self.assertRaises(FileExistsError):self.contract.claim_token(registry,'1'*32,packet,'f'*64)

    def test_synthetic_producer_trace_checks_positive_and_corrupted_value(self):
        # This committed trace was produced by producer_harness.c, not QEMU.
        # It lets Linux CI exercise the real checker without proprietary assets,
        # an installed QEMU plugin header, or a guest launch.
        with tempfile.TemporaryDirectory() as tmp:
            layout=self.fixture.build(tmp)
            text=gzip.decompress((P/'synthetic-normal.jsonl.gz').read_bytes()).decode()
            result=self.checker.check(text,layout,'1'*32)
            self.assertEqual((result['pre_boundaries'],result['memory_callbacks']),(32,4))
            rows=[json.loads(line) for line in text.splitlines()]
            row=next(r for r in rows if r['kind']=='memory');row['u32']^=1
            prefix=''.join(json.dumps(r,separators=(',',':'))+'\n' for r in rows[:-1])
            rows[-1]['sha256_prior']=hashlib.sha256(prefix.encode()).hexdigest()
            forged=prefix+json.dumps(rows[-1],separators=(',',':'))+'\n'
            with self.assertRaises(ValueError):self.checker.check(forged,layout,'1'*32)

    def test_shared_lease_requires_live_ancestor_and_stable_birth(self):
        with tempfile.TemporaryDirectory() as tmp:
            root=Path(tmp)/'pool';root.mkdir();token=root/'token0';token.mkdir()
            owner=token/'owner'
            def write_owner(pid=200):
                owner.write_text(f'pid={pid}\nstarted=2026-11-23T21:00:00Z\npurpose=i3256-dec-api-shape\nmode=shared\n')
            write_owner()
            def item(pid,ppid,argv):
                return {'pid':pid,'ppid':ppid,'start_token':pid*100,'executable_uuid':str(pid),
                        'executable_path':'/bin/bash','uid':os.getuid(),'state':'S','argv':argv}
            script=Path('/trusted/ns-boot-lock.sh')
            rows={300:item(300,200,'python runner.py --admitted'),
                  200:item(200,100,'bash /trusted/ns-boot-lock.sh shared --purpose i3256-dec-api-shape'),
                  100:item(100,1,'python runner.py --execute-once')}
            claimant=dict(rows[100]);snapshot=lambda pid:dict(rows[pid]) if pid in rows else None
            valid=self.lease.inspect(root,300,claimant,'1'*32,script,snapshot)
            self.assertEqual(valid['owner_identity']['pid'],200)
            write_owner(999)
            with self.assertRaises(ValueError):self.lease.inspect(root,300,claimant,'1'*32,script,snapshot)
            write_owner();rows[200]['start_token']+=1
            self.assertNotEqual(self.lease.inspect(root,300,claimant,'1'*32,script,snapshot),valid)
            rows[200]['start_token']-=1
            wrong=dict(claimant,start_token=1)
            with self.assertRaises(ValueError):self.lease.inspect(root,300,wrong,'1'*32,script,snapshot)
            rows[300]['ppid']=100
            with self.assertRaises(ValueError):self.lease.inspect(root,300,claimant,'1'*32,script,snapshot)
            # A forged NS_BOOT_ADMITTED marker has no token/owner ancestor.
            rows[300]['ppid']=200;owner.unlink();token.rmdir()
            with self.assertRaisesRegex(ValueError,'no unique canonical shared lease'):
                self.lease.inspect(root,300,claimant,'1'*32,script,snapshot)

    def test_registry_directory_sync_failure_refuses(self):
        import errno
        import stat
        with tempfile.TemporaryDirectory() as tmp:
            registry=Path(tmp)/'registry';packet=Path(tmp)/'packet';packet.mkdir()
            actual=os.fsync;directory_syncs=[]
            def fail_last(fd):
                if stat.S_ISDIR(os.fstat(fd).st_mode):
                    directory_syncs.append(fd)
                    if len(directory_syncs)==3:raise OSError(errno.EIO,'synthetic directory sync failure')
                return actual(fd)
            with patch('os.fsync',side_effect=fail_last):
                with self.assertRaises(OSError):self.contract.claim_token(registry,'2'*32,packet,'f'*64)
            self.assertTrue((registry/('2'*32+'.json')).exists())
            with self.assertRaises(FileExistsError):self.contract.claim_token(registry,'2'*32,packet,'f'*64)
        with tempfile.TemporaryDirectory() as tmp:
            registry=Path(tmp)/'registry';packet=Path(tmp)/'packet';packet.mkdir()
            with patch('os.fsync',side_effect=OSError(errno.EINVAL,'unsupported directory sync')):
                with self.assertRaises(OSError):self.contract.claim_token(registry,'3'*32,packet,'f'*64)
            self.assertFalse((registry/('3'*32+'.json')).exists())

    def test_fixture_and_checker_reject_unsealed_prefix(self):
        with tempfile.TemporaryDirectory() as tmp:
            layout=self.fixture.build(tmp)
            self.assertEqual((Path(tmp)/'fixture.rom').stat().st_size,1048576)
            self.assertEqual(layout['words'][str(layout['sites']['rfi'])],0x4c000064)
            with self.assertRaises((ValueError,KeyError,IndexError)):
                self.checker.check('{"schema":2}\n',layout,'1'*32)

if __name__=='__main__':unittest.main()
