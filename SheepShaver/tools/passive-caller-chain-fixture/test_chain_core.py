#!/usr/bin/env python3
"""Adversarial HOST ONLY reducer controls; compilation failures are never skips."""
import copy
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location('chain_check', HERE / 'check_chain.py')
checker = importlib.util.module_from_spec(spec)
spec.loader.exec_module(checker)

DRIVER = r'''
#include "chain_core.hpp"
#include <cerrno>
#include <cstring>
#include <iostream>
using namespace ns_chain;
int main(int argc,char**) {
    Identity id{}; uint64_t token; size_t n;
    if(!(std::cin>>id.cpu>>id.thread>>id.scope>>id.depth>>token>>n)||n>9)return 91;
    Code codes[9]{};
    for(size_t i=0;i<n;++i)std::cin>>codes[i].instance>>codes[i].decode>>codes[i].begin>>codes[i].end;
    Code original[9];std::memcpy(original,codes,sizeof codes);
    Core core;errno=EDOM;core.begin(id,token,codes,n);
    if(argc>1)core.begin(id,token,codes,n);
    size_t count;if(!(std::cin>>count)||count>100)return 92;
    for(size_t i=0;i<count;++i){
        Event e{};unsigned kind;
        std::cin>>kind>>e.owner.cpu>>e.owner.thread>>e.owner.scope>>e.owner.depth>>e.invocation>>e.instance>>e.decode>>e.epoch>>e.pc>>e.opcode>>e.target>>e.taken;
        if (!std::cin) {
            return 93;
        }
        e.kind = static_cast<Kind>(kind);
        Event before=e;core.observe(e);
        if(std::memcmp(&e,&before,sizeof e))return 94;
    }
    const char *v=core.verdict();(void)core.size();(void)core.event(10000);
    if(errno!=EDOM||std::memcmp(original,codes,sizeof codes))return 95;
    std::cout<<v<<"\n";return 0;
}
'''
KINDS = ['EDGE', 'ARRIVAL', 'CONTINUE', 'PRE', 'POST_ASSIGN', 'POST_NOTIFY', 'GAP', 'LOSS']


def good():
    identity = dict(cpu=1, thread=2, scope=3, depth=1)
    codes = [dict(instance=i + 1, decode=101 + i, begin=start, end=end) for i, (start, end) in enumerate([(0xf0ff00, 0xf0ff04), (0xf10000, 0xf1001c), (0xf104a8, 0xf104ac), (0xf10604, 0xf10608)])]
    def event(kind, block, pc, opcode=0, target=0):
        return dict(kind=kind, owner=identity.copy(), invocation=42, instance=block, decode=100 + block, epoch=0, pc=pc, opcode=opcode, target=target, taken=True)
    events = [event('EDGE', 1, 0xf0ff00, 0x48000100, 0xf10000), event('ARRIVAL', 2, 0xf10000), event('EDGE', 2, 0xf10018, 0x48000490, 0xf104a8), event('ARRIVAL', 3, 0xf104a8), event('EDGE', 3, 0xf104a8, 0x4800015c, 0xf10604), event('ARRIVAL', 4, 0xf10604)]
    events += [event(k, 4, 0xf10604, 0x7d9903a6) for k in ('PRE', 'POST_ASSIGN', 'POST_NOTIFY')]
    return dict(schema='ns-host-chain-v1', provenance='synthetic-host-modeled-boundaries', nonce='a' * 32, run='core-run', cell='positive1', source_sha256='b' * 64, binary_sha256='c' * 64, owner=identity, invocation=42, codes=codes, events=events, loss=0, normal_drain=True, modeled_boundaries=True, caller_ready=False, writer_helper='synthetic-extracted-sdr1-prefix-7d9903a6')


def expected(packet):
    return {k: packet[k] for k in checker.BINDINGS}


class ChainControls(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.root = Path(tempfile.mkdtemp(prefix='ns-chain-core-', dir='/tmp'))
        cls.serial = 0
        compiler = shutil.which('clang++') or shutil.which('c++')
        if not compiler:
            (cls.root / 'UNMEASURED.txt').write_text('Compiler absent: UNMEASURED, no passing skip\n')
            raise RuntimeError('UNMEASURED compiler absent; artifacts ' + str(cls.root))
        for name in ('chain_core.hpp', 'check_chain.py', 'test_chain_core.py'):
            shutil.copy2(HERE / name, cls.root / name)
        (cls.root / 'driver.cpp').write_text(DRIVER)
        argv = [compiler, '-std=c++17', '-Wall', '-Wextra', '-Werror', '-pedantic', '-O1', '-fsanitize=undefined', str(cls.root / 'driver.cpp'), '-o', str(cls.root / 'driver')]
        hashes = {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in cls.root.iterdir() if p.is_file()}
        (cls.root / 'preregistration.json').write_text(json.dumps(dict(argv=argv, sources=hashes, compiler=compiler, compiler_sha256=hashlib.sha256(Path(compiler).read_bytes()).hexdigest(), controls='positive; omitted/wrong/duplicate arrivals; each identity field; code reuse/unknown; gap; loss; branch; writer; contiguous continuation; errno/state preservation'), indent=2) + '\n')
        result = subprocess.run(argv, capture_output=True, text=True, timeout=30)
        (cls.root / 'compile.stdout').write_text(result.stdout)
        (cls.root / 'compile.stderr').write_text(result.stderr)
        (cls.root / 'compile.exit').write_text(str(result.returncode) + '\n')
        print('CHAIN_CORE_ARTIFACTS=' + str(cls.root), flush=True)
        if result.returncode:
            raise RuntimeError('UNMEASURED compilation failed, numeric exit retained: ' + str(cls.root))
        (cls.root / 'binary.sha256').write_text(hashlib.sha256((cls.root / 'driver').read_bytes()).hexdigest() + '\n')

    def core(self, packet, repeat=False):
        cls = type(self)
        cls.serial += 1
        stem = self.root / ('case-%03d' % cls.serial)
        identity = packet['owner']
        lines = [' '.join(str(identity[k]) for k in ('cpu', 'thread', 'scope', 'depth')) + ' %d %d' % (packet['invocation'], len(packet['codes']))]
        lines += [' '.join(str(c[k]) for k in ('instance', 'decode', 'begin', 'end')) for c in packet['codes']]
        lines += [str(len(packet['events']))]
        for e in packet['events']:
            lines.append(' '.join(map(str, [KINDS.index(e['kind']), *(e['owner'][k] for k in ('cpu', 'thread', 'scope', 'depth')), *(e[k] for k in ('invocation', 'instance', 'decode', 'epoch', 'pc', 'opcode', 'target')), int(e['taken'])])))
        data = '\n'.join(lines) + '\n'
        stem.with_suffix('.input').write_text(data)
        stem.with_suffix('.packet.json').write_text(json.dumps(packet, sort_keys=True) + '\n')
        argv = [str(self.root / 'driver')] + (['repeat'] if repeat else [])
        result = subprocess.run(argv, input=data, text=True, capture_output=True, timeout=5)
        stem.with_suffix('.receipt.json').write_text(json.dumps(dict(argv=argv, exit=result.returncode, stdout=result.stdout, stderr=result.stderr), indent=2) + '\n')
        self.assertEqual(result.returncode, 0, str(stem))
        return result.stdout.strip()

    def both(self, packet, verdict):
        self.assertEqual(self.core(packet), verdict)
        answer = checker.check(packet, expected(packet))
        self.assertEqual(answer, dict(verdict=verdict, caller_ready=False, host_chain_only=verdict == 'HOST_CHAIN_ONLY'))

    def test_positive(self):
        self.both(good(), 'HOST_CHAIN_ONLY')

    def test_arrival_adversaries(self):
        for index in (1, 3, 5):
            for mode in ('missing', 'wrong', 'duplicate'):
                with self.subTest(index=index, mode=mode):
                    p = good()
                    if mode == 'missing': del p['events'][index]
                    elif mode == 'duplicate': p['events'].insert(index, copy.deepcopy(p['events'][index]))
                    else: p['events'][index]['pc'] += 4
                    verdict = 'REFUSED_CODE_INSTANCE' if mode == 'wrong' and index in (3, 5) else 'REFUSED_ARRIVAL'
                    self.both(p, verdict)

    def test_owner_token_and_depth(self):
        for key in ('cpu', 'thread', 'scope', 'depth', 'invocation'):
            for index in (1, 4, 8):
                with self.subTest(key=key, index=index):
                    p = good()
                    if key == 'invocation': p['events'][index][key] += 1
                    else: p['events'][index]['owner'][key] += 1
                    self.both(p, 'REFUSED_IDENTITY')

    def test_code_instance_and_registry(self):
        for key in ('instance', 'decode'):
            p = good(); p['events'][6][key] += 100
            self.both(p, 'REFUSED_CODE_INSTANCE')
            p = good(); p['codes'][1][key] = p['codes'][0][key]
            self.both(p, 'REFUSED_CODE_INSTANCE')
        p = good(); p['codes'][1]['begin'] = p['codes'][0]['begin']
        self.both(p, 'REFUSED_CODE_INSTANCE')
        p = good(); p['codes'][1]['end'] += 1
        self.both(p, 'REFUSED_CODE_INSTANCE')
        p = good(); p['codes'] *= 2; p['codes'].append(p['codes'][0].copy())
        self.both(p, 'REFUSED_CODE_INSTANCE')

    def test_gap_loss_and_sticky_refusal(self):
        for kind, verdict in [('GAP', 'REFUSED_TRANSFER_GAP'), ('LOSS', 'REFUSED_LOSS')]:
            p = good(); e = copy.deepcopy(p['events'][5]); e.update(kind=kind, epoch=1)
            p['events'].insert(6, e)
            self.both(p, verdict)
        p = good(); p['events'][6]['epoch'] = 1
        self.both(p, 'REFUSED_TRANSFER_GAP')
        p = good(); p['loss'] = 1
        self.assertEqual(checker.check(p, expected(p))['verdict'], 'REFUSED_LOSS')
        p = good(); p['events'] *= 8
        self.assertEqual(checker.check(p, expected(p))['verdict'], 'REFUSED_LOSS')
        self.assertNotEqual(self.core(p), 'HOST_CHAIN_ONLY')

    def test_branch_selected_semantics(self):
        for key, value in [('target', 0xf10004), ('opcode', 0x60000000), ('taken', False), ('pc', 0xf0fefc)]:
            p = good(); p['events'][0][key] = value
            self.both(p, 'REFUSED_EDGE' if key != 'pc' else 'REFUSED_CODE_INSTANCE')
        # A taken BC has the same signed displacement rule but requires B's
        # external CR/CTR oracle; the local reducer claims arithmetic only.
        p = good(); p['events'][0]['opcode'] = 0x41820100
        self.both(p, 'HOST_CHAIN_ONLY')

    def test_review_invalid_bcctr(self):
        p = good(); p['events'][0]['opcode'] = 0x4e000420
        self.both(p, 'REFUSED_EDGE')
        p = good(); p['events'][0]['opcode'] = 0x4e800420
        self.both(p, 'HOST_CHAIN_ONLY')

    def test_review_arrival_block_entry(self):
        p = good(); p['codes'][1]['begin'] -= 4
        self.both(p, 'REFUSED_ARRIVAL')

    def test_malformed_core_identity(self):
        for key in ('cpu', 'thread', 'scope', 'depth'):
            p = good(); p['owner'][key] = 0
            self.assertEqual(self.core(p), 'REFUSED_IDENTITY')
        p = good(); p['invocation'] = 0
        self.assertEqual(self.core(p), 'REFUSED_IDENTITY')

    def test_writer_coverage(self):
        p = good(); p['events'][6]['opcode'] = 0x60000000
        self.both(p, 'REFUSED_COVERAGE')
        p = good(); p['events'][7]['opcode'] ^= 1
        self.both(p, 'REFUSED_CODE_INSTANCE')
        for index in (6, 7, 8):
            p = good(); del p['events'][index]
            self.both(p, 'REFUSED_COVERAGE' if index == 8 else 'REFUSED_ARRIVAL')
        p = good(); p['events'].append(copy.deepcopy(p['events'][-1]))
        self.both(p, 'REFUSED_ARRIVAL')
        self.assertEqual(self.core(good(), repeat=True), 'REFUSED_IDENTITY')

    def test_contiguous_crossing(self):
        p = good(); p['codes'][1]['end'] = 0xf10010
        p['codes'].append(dict(instance=5, decode=105, begin=0xf10010, end=0xf1001c))
        p['events'][2].update(instance=5, decode=105)
        cont = copy.deepcopy(p['events'][1]); cont.update(kind='CONTINUE', pc=0xf1000c, target=0xf10010)
        arrival = copy.deepcopy(cont); arrival.update(kind='ARRIVAL', pc=0xf10010, instance=5, decode=105, target=0)
        p['events'][2:2] = [cont, arrival]
        self.both(p, 'HOST_CHAIN_ONLY')
        bad = copy.deepcopy(p); bad['events'][2]['pc'] -= 4
        self.both(bad, 'REFUSED_ARRIVAL')
        bad = copy.deepcopy(p); del bad['events'][3]
        self.both(bad, 'REFUSED_ARRIVAL')
        bad = copy.deepcopy(p); bad['events'][2]['target'] = 0xf10604
        self.both(bad, 'REFUSED_ARRIVAL')

    def test_input_harness_bindings_and_types(self):
        for key in checker.BINDINGS:
            p = good(); ex = expected(p); p[key] = ('d' if key.endswith('sha256') else 'e') * len(p[key])
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, 'FATAL_HARNESS_IDENTITY'):
                checker.check(p, ex)
        for mutate in [lambda p: p.update(caller_ready=True), lambda p: p.update(writer_helper='unknown-fallback'), lambda p: p['events'][0].update(invocation=True), lambda p: p['events'][0].update(taken=1), lambda p: p['owner'].update(depth=0), lambda p: p.update(extra=True), lambda p: p['events'][0]['owner'].update(cpu=-1), lambda p: p.update(provenance='runtime')]:
            p = good(); mutate(p)
            with self.assertRaisesRegex(ValueError, 'FATAL_HARNESS_IDENTITY'):
                checker.check(p, expected(p))
        with self.assertRaisesRegex(ValueError, 'duplicate JSON key'):
            json.loads('{"owner":1,"owner":2}', object_pairs_hook=checker.unique_pairs)
        for key in ('normal_drain', 'modeled_boundaries'):
            p = good(); p[key] = False
            self.assertEqual(checker.check(p, expected(p))['verdict'], 'REFUSED_COVERAGE')

    def test_cli_refuses_runtime_and_bad_nonce(self):
        p = good(); path = self.root / 'cli-packet.json'; path.write_text(json.dumps(p))
        argv = [os.sys.executable, str(HERE / 'check_chain.py'), str(path)]
        for key, value in expected(p).items(): argv += ['--' + key.replace('_', '-'), value]
        for suffix, exitcode, text in [([], 0, 'HOST_CHAIN_ONLY'), (['--require-caller'], 3, 'REFUSED_RUNTIME_CALLER'), (['--nonce', 'd' * 32], 4, 'FATAL_HARNESS_IDENTITY')]:
            r = subprocess.run(argv + suffix, capture_output=True, text=True, timeout=5)
            name = 'cli-' + str(exitcode)
            (self.root / (name + '.json')).write_text(json.dumps(dict(argv=argv + suffix, exit=r.returncode, stdout=r.stdout, stderr=r.stderr), indent=2) + '\n')
            self.assertEqual(r.returncode, exitcode); self.assertIn(text, r.stdout)


if __name__ == '__main__':
    unittest.main()
