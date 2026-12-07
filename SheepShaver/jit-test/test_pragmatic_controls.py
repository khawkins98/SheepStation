#!/usr/bin/env python3
"""Portable driver integrity controls; no Unicorn, compiler, assets or skips."""
import copy
import hashlib
import json
from pathlib import Path
import runpy
import os
import shutil
import subprocess
import tempfile
import unittest
from unittest.mock import patch

m = runpy.run_path(str(Path(__file__).with_name('pragmatic-differential.py')))


def fixture():
    case = m['generate'](0)
    case['words'] = [0x38e70002, 0x38630001, 0x7c831a14, 0x394a0005]
    n = len(case['words'])+1
    event = dict(pc=m['ENTRY'], next=m['ENTRY']+4*n, executed=n, bridges=0, native=True, static=n, bytes=80)
    # The terminal blr makes next noncontiguous; the path uses only the prefix.
    event['next'] = m['TERMINAL']
    # Model actual block partition: straight-line body then separate blr block.
    event['executed'] -= 1; event['static'] -= 1; event['next'] = m['ENTRY']+4*(n-1)
    tail = dict(event, pc=event['next'], next=m['TERMINAL'], executed=1, static=1)
    state = dict(lane='legacy-native', pc=m['TERMINAL'], steps=n, native_calls=2,
                 fallback=0,bridges=0,max_block=n-1,outer_fallback=0,inline_bridges=0,
                 interpreter_steps=0,native_steps=n, events=[event,tail])
    result = dict(first_divergence=dict(native=['gpr',4]), mismatch=dict(interpreter=[],native=['gpr']),
                  reference=dict(gpr=[0]*32),native=state,
                  trace=[m['ENTRY']+4*i for i in range(n)])
    return case, result


class IntegrityControls(unittest.TestCase):
    def test_frozen_corpus_identity(self):
        data = json.dumps([m['generate'](i) for i in range(1000)],sort_keys=True,separators=(',',':'))+'\n'
        self.assertEqual(hashlib.sha256(data.encode()).hexdigest(),'e76b3110da2a0deb10129cf42f5a9363c36ea4f6b9e617deb94b4c66ef8c5b5b')

    def test_owned_binary_replacement_and_corruption(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory); source = root/'source'; source.write_bytes(b'original')
            binary = m['pin_executable'](source, root)
            source.write_bytes(b'replacement'); binary.verify()
            binary.path.chmod(0o755); binary.path.write_bytes(b'corrupt')
            with self.assertRaisesRegex(RuntimeError,'snapshot changed'):
                binary.verify()

    def test_witness_corruptions(self):
        _, result = fixture(); state = result['native']; m['validate_state'](state,True)
        for key, value in [('lane','interpreter-bridge'),('pc',0),('steps',256),('native_calls',0),('max_block',1),
                           ('fallback',1),('outer_fallback',1),('inline_bridges',1),('interpreter_steps',1),('bridges',1),('native_steps',0)]:
            with self.subTest(key=key), self.assertRaises(RuntimeError):
                m['validate_state'](dict(state,**{key:value}),True)

    def test_all_compared_architectural_elements(self):
        a = dict(gpr=[0]*32,cr=0,xer=0,lr=0,ctr=0,pc=0,msr=0,memory='00'*256,steps=1)
        for field in m['FIELDS']:
            b = copy.deepcopy(a)
            if field == 'gpr': b[field][4] = 1
            elif field == 'memory': b[field] = '00'*7+'01'+'00'*248
            else: b[field] += 1
            self.assertEqual(m['differences'](a,b),[field])
            self.assertEqual(m['divergent_element'](a,b),[field,4 if field=='gpr' else 7 if field=='memory' else None])

    def test_trajectory_and_conserved_events(self):
        case,result = fixture(); m['validate_events'](result['native'],case,result['trace'])
        for key,value in [('pc',0),('next',0),('executed',0),('bridges',1),('static',0)]:
            bad = copy.deepcopy(result['native']); bad['events'][0][key]=value
            with self.subTest(key=key), self.assertRaises(RuntimeError):
                m['validate_events'](bad,case,result['trace'])
        bad=copy.deepcopy(result['native']);bad['events'].pop()
        with self.assertRaises(RuntimeError): m['validate_events'](bad,case,result['trace'])

    def test_dependency_ids_edges_and_relocation(self):
        case,result = fixture(); certificate=m['dependency_certificate'](case,result)
        self.assertEqual([n['id'] for n in certificate['nodes']],[1,2])
        self.assertEqual(certificate['edges'],[[1,2,3]])
        reduced=copy.deepcopy(case);reduced['words']=case['words'][1:3];reduced['instruction_ids']=[1,2]
        r=copy.deepcopy(result);r['trace']=[m['ENTRY']+4*i for i in range(3)]
        r['native']['events'][0].update(next=m['ENTRY']+8,executed=2,static=2)
        c=m['dependency_certificate'](reduced,r)
        self.assertTrue(m['same_dependency'](certificate,c))
        self.assertNotEqual(certificate['dynamic_instances'],c['dynamic_instances'])
        c['edges'][0][2]=5
        self.assertFalse(m['same_dependency'](certificate,c))

    def test_dependency_missing_duplicate_changed_ids(self):
        case,result=fixture(); baseline=m['dependency_certificate'](case,result)
        for ids in ([0,0,2,3],[0,1,2]):
            with self.assertRaises(RuntimeError): m['dependency_certificate'](dict(case,instruction_ids=ids),result)
        changed=m['dependency_certificate'](dict(case,instruction_ids=[0,9,2,3]),result)
        self.assertFalse(m['same_dependency'](baseline,changed))

    def test_dependency_bridge_split_single_and_unsupported(self):
        case,result=fixture()
        for change in ('bridge','split','missing','scalar','interp','single'):
            c,r=copy.deepcopy(case),copy.deepcopy(result)
            if change=='bridge': r['native']['events'][0]['bridges']=1
            elif change=='split': r['native']['events'][0]['executed']=2;r['native']['events'][0]['next']=m['ENTRY']+8
            elif change=='missing': r['native']['events']=[]
            elif change=='scalar': r['first_divergence']['native']=['cr',None]
            elif change=='interp': r['mismatch']['interpreter']=['gpr']
            elif change=='single': c['words'][1]=0x38600001
            if change=='single':
                # A constant-producing producer still has an edge to consumer;
                # replace consumer with independent addi to remove the edge.
                c['words'][2]=0x38800001
            with self.subTest(change=change),self.assertRaises(RuntimeError):
                m['dependency_certificate'](c,r)
        for word in (0x7c831a15,0x7c831e14,0x90610000,0x80c10000,0x48000004,0x7c831914):
            c=copy.deepcopy(case);c['words'][0]=word
            with self.subTest(word=hex(word)),self.assertRaises(RuntimeError):m['dependency_certificate'](c,result)

    def test_delete_forward_branch_relocation(self):
        self.assertEqual(m['delete_word']([0x48000008,0x60000000,0x38630001],1),[0x48000004,0x38630001])

    def test_changed_element_value_or_opcode_cannot_preserve(self):
        case,result=fixture();certificate=m['dependency_certificate'](case,result)
        for key,value in [('element',['gpr',5]),('expected',1)]:
            bad=copy.deepcopy(certificate);bad[key]=value
            self.assertFalse(m['same_dependency'](certificate,bad))
        c=copy.deepcopy(case);c['words'][1]=0x38630002
        self.assertFalse(m['same_dependency'](certificate,m['dependency_certificate'](c,result)))

    def test_final_mutant_replay_must_qualify(self):
        control=runpy.run_path(str(Path(__file__).with_name('pragmatic-native-control.py')))
        case,result=fixture();result['reference']['gpr'][4]=12
        result['native']['gpr']=[0]*32
        certificate=m['dependency_certificate'](case,result)
        control['require_mutant_replay'](case,certificate,result)
        for change in ('vanished','other-element','interp','expected','observed','edge'):
            r,c=copy.deepcopy(result),copy.deepcopy(certificate)
            if change=='vanished':r['mismatch']['native']=[]
            elif change=='other-element':r['first_divergence']['native']=['gpr',5]
            elif change=='interp':r['mismatch']['interpreter']=['gpr']
            elif change=='expected':r['reference']['gpr'][4]=14
            elif change=='observed':r['native']['gpr'][4]=1
            elif change=='edge':c['edges'][0][2]=5
            with self.subTest(change=change),self.assertRaises(RuntimeError):
                control['require_mutant_replay'](case,c,r)

    def test_build_wrapper_owner_handoff_and_refusal(self):
        # Exercise the actual maintained shell wrapper against a bounded stub
        # whose internal failed observation must NOT abort successful acquire.
        # No real host lock or emulator build is touched by this regression.
        for lock_return in (0,3):
            with self.subTest(lock_return=lock_return),tempfile.TemporaryDirectory() as directory:
                root=Path(directory);here=root/'SheepShaver/jit-test';here.mkdir(parents=True)
                tools=root/'tools';tools.mkdir();bins=root/'bin';bins.mkdir()
                shutil.copyfile(Path(__file__).with_name('build-pragmatic.sh'),here/'build-pragmatic.sh')
                (tools/'gates.sh').write_text('gates_host_lock_acquire() { local status=owner-path; false; return %d; }\ngates_host_lock_release() { return 0; }\n' % lock_return)
                (tools/'gate_receipt.py').write_text('import json,sys\np=sys.argv[2]\nwith open(p,"a") as f:f.write(json.dumps(sys.argv[1:])+"\\n")\n')
                make=bins/'make';make.write_text('#!/bin/bash\necho simulated-build\n');make.chmod(0o755)
                output=root/'evidence'
                env=dict(os.environ,PATH=str(bins)+os.pathsep+os.environ['PATH'])
                run=subprocess.run(['bash',str(here/'build-pragmatic.sh'),str(output)],env=env,capture_output=True,text=True,timeout=10)
                self.assertEqual(run.returncode,lock_return,run.stderr)
                events=[json.loads(line) for line in (output/'invocation.json').read_text().splitlines()]
                self.assertEqual(events[-1][-1],'PASS' if not lock_return else 'UNMEASURED')
                self.assertEqual((output/'build.log').exists(),not lock_return)

    def test_build_receipt_refusals(self):
        with tempfile.TemporaryDirectory() as directory:
            path=Path(directory)/'receipt.json';binary=Path(directory)/'binary';binary.write_bytes(b'bytes')
            source=dict(head=dict(status='MEASURED',value='head'),tracked_delta=dict(sha256=hashlib.sha256(b'').hexdigest()))
            good=dict(schema_version=1,complete=True,status='PASS',source_endpoint_equal=True,exit_status=0,
                      source=source,source_finish=source,gates=[dict(name='build-ss',status='PASS',exit_status=0)],
                      binary_observations=[dict(stage='after-build:build-ss',status='MEASURED',sha256=m['sha'](binary))])
            def run(value):
                path.write_text(json.dumps(value))
                with patch.dict(m['validate_build_receipt'].__globals__,subprocess=type('Git',(),dict(check_output=staticmethod(lambda argv,**kw:'head' if 'rev-parse' in argv else b'')))):
                    return m['validate_build_receipt'](path,binary)
            run(good)
            for key,value in [('complete',False),('status','FAIL'),('source_endpoint_equal',False),('exit_status',1),('gates',[]),('binary_observations',[])]:
                with self.subTest(key=key),self.assertRaises(RuntimeError):run(dict(good,**{key:value}))
            bad=copy.deepcopy(good);bad['source']['head']['value']='other'
            with self.assertRaises(RuntimeError):run(bad)


if __name__ == '__main__':
    unittest.main(verbosity=2)
