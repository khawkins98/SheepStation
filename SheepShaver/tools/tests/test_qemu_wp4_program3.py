#!/usr/bin/env python3
"""Actual callback harness controls; synthetic, never live QEMU evidence."""
import hashlib,importlib.util,json,os,pathlib,shlex,shutil,subprocess,sys,tempfile,unittest
HERE=pathlib.Path(__file__).resolve().parents[1]
spec=importlib.util.spec_from_file_location('schema3',HERE/'qemu_oracle/qemu-wp4-program3.py');oracle=importlib.util.module_from_spec(spec);spec.loader.exec_module(oracle)
NONCE='123456789abcdef0';RUN='11112222333344445555666677778888';BUILD='1864f5504007e2ba'
def before(mode):
 word=oracle.old.CAUSE[mode]
 return (f'WP4BEFOREv1 nonce={NONCE} mode={mode} build={BUILD} descriptor=00400000 toc=00500000 entry=00100000 pc=0010000c word={word} hi=12345678 lo=9abcdef0 words=7c651b78,7c862378,38e06a17,{word},7ce33b78,4e800020\r')
def check(log,mode='illegal',after=None,stop='return'):return oracle.check(log,before(mode),nonce=NONCE,run=RUN,build=BUILD,mode=mode,after=after,stop=stop)
class Producer(unittest.TestCase):
 @classmethod
 def setUpClass(cls):
  cls.tmp=tempfile.TemporaryDirectory();cls.exe=pathlib.Path(cls.tmp.name)/'harness'
  inc=next((pathlib.Path(p) for p in [os.environ.get('QEMU_PLUGIN_INCLUDE',''),'/opt/homebrew/include','/usr/local/include','/usr/include'] if p and (pathlib.Path(p)/'qemu-plugin.h').is_file()),None)
  cc=shutil.which(os.environ.get('CC','cc'));pkg=shutil.which('pkg-config')
  if not (inc and cc and pkg):raise unittest.SkipTest('UNMEASURED: actual qemu-plugin.h, cc, or pkg-config unavailable')
  r=subprocess.run([pkg,'--cflags','--libs','glib-2.0'],capture_output=True,text=True, timeout=120)
  if r.returncode:raise unittest.SkipTest('UNMEASURED: glib-2.0 pkg-config unavailable')
  flags=shlex.split(r.stdout)
  subprocess.run([cc,'-std=c11','-O2','-Wall','-Wextra','-Werror','-I'+str(inc),'-I'+str(HERE/'qemu_oracle'),str(HERE/'qemu_oracle/qemu-wp4-program3-harness.c'),'-o',str(cls.exe),*flags],check=True, timeout=120)
 @classmethod
 def tearDownClass(cls):cls.tmp.cleanup()
 def run_case(self,case,mode='illegal',stop=None):
  cmd=[str(self.exe),case,mode]+([stop] if stop is not None else [])
  return subprocess.check_output(cmd,text=True, timeout=120)
 def test_synthetic_fixture_matches_current_actual_harness(self):
  self.assertEqual(self.run_case('good'),(HERE/'test-data/wp4-program3/synthetic-illegal.jsonl').read_text())
  self.assertEqual(self.run_case('v3-post-continued-storm','privileged','continued'),(HERE/'test-data/wp4-program3/synthetic-privileged.jsonl').read_text())
 def test_two_causes_and_optional_after(self):
  for mode in ('illegal','privileged'):
   with self.subTest(mode=mode):
    log=self.run_case('good',mode);r=check(log,mode);self.assertEqual(r['status'],'unmeasured');self.assertTrue(r['structural_vector_outside_pre']);self.assertTrue(r['structural_source_to_first_boundary']);self.assertTrue(r['structural_stub_returned']);self.assertEqual(r['target_backing'],'unmeasured');self.assertFalse(r['after_bound']);self.assertEqual(r['handler_completion'],'unmeasured')
    after=f'WP4AFTERv1 nonce={NONCE} mode={mode} build={BUILD} returned=00006a17\r';self.assertTrue(check(log,mode,after)['after_bound'])
 def test_combined_vector_tb_and_real_callback_refusal(self):
  for mode in ('illegal','privileged'):
   with self.subTest(mode=mode):
    split=check(self.run_case('good',mode),mode)
    combined=check(self.run_case('v3-combined',mode),mode)
    self.assertEqual(combined,split)
    with self.assertRaises(oracle.Refused):check(self.run_case('v3-combined-wrong-ea',mode),mode)
 def test_current_and_system_table_arithmetic_controls(self):
  for case in ('v3-task-table','v3-system-table'):
   with self.subTest(case=case):
    r=check(self.run_case(case));self.assertTrue(r['structural_source_to_first_boundary']);self.assertEqual(r['target_backing'],'unmeasured')
 def test_actual_producer_refuses_operand_memory_and_state_mutants(self):
  for scenario in ('v3-omit-step','v3-bad-word','v3-wrong-pa','v3-wrong-ea','v3-io','v3-wide','v3-value-type','v3-zero-target','v3-high-target','v3-unaligned-target','v3-missing-load','v3-duplicate-load','v3-bad-r1','v3-bad-lr','v3-bad-outside-lr','v3-discon','v3-store','v3-little','v3-no-hardware','v3-null-proxy','v3-missing-proxy','v3-wrong-proxy','v3-short','v3-read-fail','diag-ambiguous-feature','diag-missing-feature'):
   with self.subTest(scenario=scenario):
    log=self.run_case(scenario);self.assertIn('"status":"refused"',log)
    with self.assertRaises(oracle.Refused):check(log)
 def test_each_vector_instruction_pc_word_and_omission_refuses(self):
  for i in range(8):
   for mutation in ('omit-step','bad-word','bad-pc'):
    with self.subTest(index=i,mutation=mutation):
     log=self.run_case(f'v3-{mutation}-{i}')
     self.assertIn('"status":"refused"',log)
     with self.assertRaises(oracle.Refused):check(log)
 def test_not_reached_is_not_a_backing_result(self):
  r=check(self.run_case('wrong-nonce'));self.assertEqual(r['status'],'unmeasured');self.assertEqual(r['reason'],'source-to-boundary-incomplete');self.assertFalse(r['structural_source_to_first_boundary'])
 def test_outside_is_only_bounded_pre_boundary(self):
  r=check(self.run_case('v3-stop-at-outside'));self.assertEqual(r['status'],'unmeasured');self.assertTrue(r['structural_vector_outside_pre']);self.assertTrue(r['structural_source_to_first_boundary']);self.assertFalse(r['structural_outside_next_distinct_tb']);self.assertFalse(r['structural_stub_returned'])
 def test_checker_rejects_removed_reordered_and_corrupt_rows(self):
  raw=self.run_case('good');prefix=oracle.PREFIX;rows=[json.loads(x[len(prefix):]) for x in raw.splitlines() if x.startswith(prefix)]
  for i in range(len(rows)-1):
   mutated=rows[:i]+rows[i+1:];mutated=[dict(x,seq=j+1) for j,x in enumerate(mutated)];mutated[-1]['records']=len(mutated);log=''.join(prefix+json.dumps(x)+'\n' for x in mutated)
   with self.subTest(removed=i),self.assertRaises(oracle.Refused):check(log)
  for kind,key,value in [('vector-supplier-read','ea','00000000'),('vector-supplier-read','value','00000000'),('vector-outside-pre','lr','00000728'),('stub-resumed','sp','00000000')]:
   mutated=[dict(r) for r in rows];next(r for r in mutated if r['kind']==kind)[key]=value
   with self.subTest(kind=kind,key=key),self.assertRaises(oracle.Refused):check(''.join(prefix+json.dumps(r)+'\n' for r in mutated))
 def test_actual_memory_callback_forbids_register_and_debug_reads(self):
  for call,expected in [('qemu_plugin_read_register(reg_handle[R_R1],reg_bytes);',10),('qemu_plugin_read_memory_vaddr(0,mem_bytes,4);',11)]:
   with self.subTest(call=call),tempfile.TemporaryDirectory() as d:
    d=pathlib.Path(d)
    for name in ('qemu-wp4-program3-plugin.c','qemu-wp4-program3-harness.c','qemu-wp4-program3-vector.inc'):
     text=(HERE/'qemu_oracle'/name).read_text()
     if name.endswith('vector.inc'):
      marker='    qemu_plugin_mem_value v=qemu_plugin_mem_get_value(info);';self.assertIn(marker,text);text=text.replace(marker,'    '+call+'\n'+marker)
     (d/name).write_text(text)
    flags=shlex.split(subprocess.check_output(['pkg-config','--cflags','--libs','glib-2.0'],text=True, timeout=60))
    inc=next(pathlib.Path(p) for p in [os.environ.get('QEMU_PLUGIN_INCLUDE',''),'/opt/homebrew/include','/usr/local/include','/usr/include'] if p and (pathlib.Path(p)/'qemu-plugin.h').is_file())
    exe=d/'mutant';subprocess.run([shutil.which(os.environ.get('CC','cc')),'-std=c11','-O2','-Wall','-Wextra','-Werror','-I'+str(inc),'-I'+str(d),str(d/'qemu-wp4-program3-harness.c'),'-o',str(exe),*flags],check=True, timeout=120)
    self.assertEqual(subprocess.run([str(exe),'good','illegal'],stdout=subprocess.DEVNULL, timeout=30).returncode,expected)
 def test_bounded_stop_outside_and_continued_survive_post_stop_storm(self):
  self.assertEqual(self.run_case('good','illegal','return'),self.run_case('good','illegal'))
  for mode in ('illegal','privileged'):
   after=f'WP4AFTERv1 nonce={NONCE} mode={mode} build={BUILD} returned=00006a17\r'
   with self.subTest(mode=mode,stop='outside'):
    log=self.run_case('v3-post-outside-storm',mode,'outside')
    self.assertIn('"stop":"outside"',log);self.assertIn('"status":"unmeasured"',log);self.assertIn('"reason":"bounded-outside-observed"',log);self.assertNotIn('"kind":"outside-next-distinct-tb"',log)
    r=check(log,mode,stop='outside')
    self.assertEqual(r['status'],'unmeasured');self.assertEqual(r['reason'],'target-backing-unmeasured')
    self.assertTrue(r['structural_source_to_first_boundary']);self.assertTrue(r['structural_vector_outside_pre'])
    self.assertFalse(r['structural_outside_next_distinct_tb']);self.assertFalse(r['structural_stub_returned'])
    self.assertEqual(r['target_backing'],'unmeasured');self.assertEqual(r['handler_completion'],'unmeasured');self.assertFalse(r['after_bound'])
    for bad_stop in ('return','continued'):
     with self.assertRaises(oracle.Refused):check(log,mode,stop=bad_stop)
    with self.assertRaises(oracle.Refused):check(log,mode,after=after,stop='outside')
   with self.subTest(mode=mode,stop='continued'):
    log=self.run_case('v3-post-continued-storm',mode,'continued')
    self.assertIn('"stop":"continued"',log);self.assertIn('"status":"unmeasured"',log);self.assertIn('"reason":"bounded-continued-observed"',log);self.assertNotIn('"kind":"stub-resumed"',log)
    r=check(log,mode,stop='continued')
    self.assertEqual(r['status'],'unmeasured');self.assertEqual(r['reason'],'target-backing-unmeasured')
    self.assertTrue(r['structural_source_to_first_boundary']);self.assertTrue(r['structural_vector_outside_pre'])
    self.assertTrue(r['structural_outside_next_distinct_tb']);self.assertFalse(r['structural_stub_returned'])
    self.assertEqual(r['target_backing'],'unmeasured');self.assertEqual(r['handler_completion'],'unmeasured');self.assertFalse(r['after_bound'])
    for bad_stop in ('return','outside'):
     with self.assertRaises(oracle.Refused):check(log,mode,stop=bad_stop)
    with self.assertRaises(oracle.Refused):check(log,mode,after=after,stop='continued')
  not_reached=self.run_case('wrong-nonce','illegal','outside')
  r=check(not_reached,stop='outside');self.assertEqual(r['status'],'unmeasured');self.assertEqual(r['reason'],'source-to-boundary-incomplete');self.assertFalse(r['structural_source_to_first_boundary'])
  with self.assertRaises(oracle.Refused):check(not_reached,stop='return')
  inc=self.run_case('v3-stop-at-outside','illegal','continued')
  self.assertIn('"reason":"incomplete-sequence"',inc)
  r=check(inc,stop='continued');self.assertTrue(r['structural_source_to_first_boundary']);self.assertFalse(r['structural_outside_next_distinct_tb']);self.assertFalse(r['structural_stub_returned'])
 def test_default_return_mode_still_refuses_post_continued_discon_and_tb_cap(self):
  for case,why in [('v3-post-continued-discon','unexpected-discontinuity'),('v3-post-continued-tb-cap','active-tb-cap')]:
   with self.subTest(case=case):
    log=self.run_case(case)
    self.assertIn('"status":"refused"',log);self.assertIn(f'"reason":"{why}"',log)
    with self.assertRaises(oracle.Refused):check(log)
 def test_bounded_stop_install_and_pre_stop_negative_controls(self):
  for case,stop in [('good','bogus'),('good',''),('duplicate-stop','outside'),('duplicate-stop','continued')]:
   with self.subTest(case=case,stop=stop):
    self.assertEqual(self.run_case(case,'illegal',stop).strip(),'INSTALL-REFUSED')
  for case,stop,why in [
   ('v3-discon','outside','intervening-discontinuity'),
   ('v3-discon','continued','intervening-discontinuity'),
   ('v3-pre-continued-discon','continued','unexpected-discontinuity'),
   ('v3-pre-continued-tb-cap','continued','active-tb-cap'),
   ('v3-null-proxy','outside','vector3-target-proxy'),
   ('v3-wrong-proxy','outside','vector3-target-proxy'),
   ('v3-missing-proxy','continued','vector3-target-proxy-missing'),
  ]:
   with self.subTest(case=case,stop=stop):
    log=self.run_case(case,'illegal',stop)
    self.assertIn('"status":"refused"',log);self.assertIn(f'"reason":"{why}"',log)
    with self.assertRaises(oracle.Refused):check(log,stop=stop)
class PortableChecker(unittest.TestCase):
 # This fixture is a synthetic output of the actual callback harness, not a
 # QEMU observation. It keeps substantive checker coverage on headerless CI.
 def test_fixture_and_negative_identity_and_supplier_controls(self):
  raw=(HERE/'test-data/wp4-program3/synthetic-illegal.jsonl').read_text()
  result=check(raw);self.assertTrue(result['structural_source_to_first_boundary']);self.assertEqual(result['target_backing'],'unmeasured')
  rows=[json.loads(x[len(oracle.PREFIX):]) for x in raw.splitlines() if x.startswith(oracle.PREFIX)]
  for kind,key,value in [('vector-supplier-read','ea','00000000'),('vector-outside-pre','lr','00000728'),('vector-target-translation-proxy','non_null',False),('stub-resumed','sp','00000000')]:
   mutant=[dict(r) for r in rows];next(r for r in mutant if r['kind']==kind)[key]=value
   with self.subTest(kind=kind,key=key),self.assertRaises(oracle.Refused):check(''.join(oracle.PREFIX+json.dumps(r)+'\n' for r in mutant))
  with self.assertRaises(oracle.Refused):oracle.check(raw,before('illegal'),nonce=NONCE,run='0'*32,build=BUILD,mode='illegal')
 def test_bounded_stop_checker_and_cli_controls(self):
  raw=(HERE/'test-data/wp4-program3/synthetic-illegal.jsonl').read_text()
  base=[json.loads(x[len(oracle.PREFIX):]) for x in raw.splitlines() if x.startswith(oracle.PREFIX)]
  def build_bounded(stop,cut_kind,reason,status='unmeasured',arm_stop=True,extra_rows=0):
   cut=next(i for i,r in enumerate(base) if r['kind']==cut_kind)+1+extra_rows
   rows=[dict(r) for r in base[:cut]]
   if arm_stop:rows[0]['stop']=stop
   summ=dict(base[-1],status=status,reason=reason,records=len(rows)+1)
   rows.append(summ)
   for i,r in enumerate(rows,1):r['seq']=i
   return ''.join(oracle.PREFIX+json.dumps(r)+'\n' for r in rows)
  out_log=build_bounded('outside','vector-target-translation-proxy','bounded-outside-observed')
  cont_log=build_bounded('continued','outside-next-distinct-tb','bounded-continued-observed')
  r_out=check(out_log,stop='outside')
  self.assertEqual(r_out['status'],'unmeasured');self.assertTrue(r_out['structural_source_to_first_boundary']);self.assertFalse(r_out['structural_outside_next_distinct_tb']);self.assertFalse(r_out['structural_stub_returned'])
  r_cont=check(cont_log,stop='continued')
  self.assertEqual(r_cont['status'],'unmeasured');self.assertTrue(r_cont['structural_source_to_first_boundary']);self.assertTrue(r_cont['structural_outside_next_distinct_tb']);self.assertFalse(r_cont['structural_stub_returned'])
  for log,bad_stop in [(out_log,'return'),(out_log,'continued'),(out_log,'bogus'),(cont_log,'return'),(cont_log,'outside'),(raw,'outside'),(raw,'continued')]:
   with self.subTest(bad_stop=bad_stop),self.assertRaises(oracle.Refused):check(log,stop=bad_stop)
  after=f'WP4AFTERv1 nonce={NONCE} mode=illegal build={BUILD} returned=00006a17\r'
  for log,stop in [(out_log,'outside'),(cont_log,'continued')]:
   with self.subTest(after_stop=stop),self.assertRaises(oracle.Refused):check(log,after=after,stop=stop)
  # Extra rows past stop milestone, observed status in bounded stop, or bounded reason in return mode must refuse.
  with self.assertRaises(oracle.Refused):check(build_bounded('outside','vector-target-translation-proxy','bounded-outside-observed',extra_rows=1),stop='outside')
  with self.assertRaises(oracle.Refused):check(build_bounded('continued','outside-next-distinct-tb','bounded-continued-observed',extra_rows=1),stop='continued')
  with self.assertRaises(oracle.Refused):check(build_bounded('outside','vector-target-translation-proxy','bounded-outside-observed',status='observed'),stop='outside')
  with self.assertRaises(oracle.Refused):check(build_bounded('continued','outside-next-distinct-tb','bounded-continued-observed',status='observed'),stop='continued')
  with self.assertRaises(oracle.Refused):check(build_bounded('outside','vector-target-translation-proxy','bounded-outside-observed',arm_stop=False),stop='return')
  with tempfile.TemporaryDirectory() as d:
   d=pathlib.Path(d);bf=d/'before';bf.write_bytes(before('illegal').encode('ascii'));af=d/'after';af.write_bytes(after.encode('ascii'))
   lf_out=d/'out.jsonl';lf_out.write_text(out_log);lf_cont=d/'cont.jsonl';lf_cont.write_text(cont_log)
   def cli(lf,stop=None,with_after=False):
    cmd=[sys.executable,str(HERE/'qemu_oracle/qemu-wp4-program3.py'),'--log',str(lf),'--before',str(bf),'--nonce',NONCE,'--mode','illegal','--run',RUN,'--build',BUILD]
    if stop is not None:cmd+=['--stop',stop]
    if with_after:cmd+=['--after',str(af)]
    return subprocess.run(cmd,capture_output=True,text=True, timeout=120)
   p1=cli(lf_out,'outside');self.assertEqual(p1.returncode,1);self.assertTrue(json.loads(p1.stdout)['structural_source_to_first_boundary'])
   p2=cli(lf_cont,'continued');self.assertEqual(p2.returncode,1);self.assertTrue(json.loads(p2.stdout)['structural_outside_next_distinct_tb'])
   self.assertEqual(cli(lf_out).returncode,2)
   self.assertEqual(cli(lf_out,'continued').returncode,2)
   self.assertEqual(cli(lf_cont,'outside').returncode,2)
   self.assertEqual(cli(lf_out,'outside',with_after=True).returncode,2)
 def test_privileged_continued_fixture_and_negative_controls(self):
  raw=(HERE/'test-data/wp4-program3/synthetic-privileged.jsonl').read_text()
  result=check(raw,mode='privileged',stop='continued')
  self.assertEqual(result['status'],'unmeasured');self.assertEqual(result['reason'],'target-backing-unmeasured')
  self.assertTrue(result['structural_source_to_first_boundary']);self.assertTrue(result['structural_vector_outside_pre'])
  self.assertTrue(result['structural_outside_next_distinct_tb']);self.assertFalse(result['structural_stub_returned'])
  self.assertEqual(result['target_backing'],'unmeasured');self.assertEqual(result['handler_completion'],'unmeasured')
  for bad_mode,bad_stop in [('illegal','continued'),('privileged','return'),('privileged','outside')]:
   with self.subTest(bad_mode=bad_mode,bad_stop=bad_stop),self.assertRaises(oracle.Refused):check(raw,mode=bad_mode,stop=bad_stop)
  rows=[json.loads(x[len(oracle.PREFIX):]) for x in raw.splitlines() if x.startswith(oracle.PREFIX)]
  for kind,key,value in [('physical-vector-pre','srr1','00084030'),('stub-entry-pre','word','00000000'),('vector-supplier-read','value','00000000')]:
   mutant=[dict(r) for r in rows];next(r for r in mutant if r['kind']==kind)[key]=value
   with self.subTest(kind=kind,key=key),self.assertRaises(oracle.Refused):check(''.join(oracle.PREFIX+json.dumps(r)+'\n' for r in mutant),mode='privileged',stop='continued')
 def test_frozen_schema2_source_hashes(self):
  for name,digest in [('qemu-wp4-program-plugin.c','15f2b2adacf28dcc181190848ddebb165775472eb9407d568235e1a74dfd40c3'),('qemu-wp4-program.py','bb684badc0ed01d70325eda12a1d06858cc22a1590e8da20c983b51a0a637678'),('qemu-wp4-program-vector-diag.inc','47edef40e4ea9cbf85b1e584d01526a7dfbf5b6f52f9a79c4856cf042d2f4a59')]:
   with self.subTest(name=name):self.assertEqual(hashlib.sha256((HERE/'qemu_oracle'/name).read_bytes()).hexdigest(),digest)
if __name__=='__main__':unittest.main()
