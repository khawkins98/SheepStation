#!/usr/bin/env python3
"""Asset-free production CPU/native guard controls. Retains each arm's evidence."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile


def fields(path):
    return dict(item.split('=', 1) for item in path.read_text().split() if '=' in item)


def d(op, reg=4):
    return (op << 26) | (reg << 21) | (3 << 16)


def x(xo, reg=4):
    return (31 << 26) | (reg << 21) | (3 << 16) | (6 << 11) | (xo << 1)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    output = args.output or Path(tempfile.mkdtemp(prefix='ns-native-guard-'))
    output.mkdir(parents=True, exist_ok=True)
    prefs = output / 'prefs'
    prefs.write_text('nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n')
    def mtspr(reg, spr):
        return (31 << 26) | (reg << 21) | ((spr & 31) << 16) | ((spr & ~31) << 6) | (467 << 1)
    cases = []
    for store, load, value in [(36, 32, 'a1b2c3d4'), (37, 33, 'a1b2c3d4'),
                               (38, 34, '000000d4'), (39, 35, '000000d4'),
                               (44, 40, '0000c3d4'), (45, 41, '0000c3d4'),
                               (44, 42, 'ffffc3d4'), (45, 43, 'ffffc3d4')]:
        cases.append((f'd{store}-{load}', [d(store), d(load, 5)], value, False))
    for store, load, value in [(151, 23, 'a1b2c3d4'), (183, 55, 'a1b2c3d4'),
                               (215, 87, '000000d4'), (247, 119, '000000d4'),
                               (407, 279, '0000c3d4'), (439, 311, '0000c3d4'),
                               (407, 343, 'ffffc3d4'), (439, 375, 'ffffc3d4'),
                               (662, 534, 'a1b2c3d4'), (918, 790, '0000c3d4')]:
        cases.append((f'x{store}-{load}', [0x38c00000, x(store), x(load, 5)], value, False))
    for load, store in [(48, 52), (49, 53), (50, 54), (51, 55)]:
        cases.append((f'fp{load}-{store}', [d(load, 2), d(store, 2)], None, False))
    for load, store in [(535, 663), (567, 695), (599, 727), (631, 759)]:
        cases.append((f'fp-x{load}-{store}', [0x38c00000, x(load, 2), x(store, 2)], None, False))
    for name, words in [('lmw', [d(46, 5)]), ('stmw', [d(47)]),
                         ('lswi', [x(597, 5) & ~(31 << 11)]), ('stswi', [x(725) & ~(31 << 11)]),
                         ('lwarx', [0x38c00000, x(20, 5)]),
                         ('stwcx', [0x38c00000, x(150) | 1]),
                         ('dcbz', [0x38c00000, x(1014)]),
                         ('lvx', [0x38c00000, x(103, 2)]),
                         ('stvx', [0x38c00000, x(231, 2)]),
                         ('unaligned', [d(36) | 1])]:
        cases.append((name, words, None, True))
    cases += [('store-update-offset', [d(37) | 4, d(32, 5)], 'a1b2c3d4', False),
              ('load-update-offset', [d(36) | 4, d(33, 5) | 4], 'a1b2c3d4', False),
              ('x-store-update-offset', [0x38c00004, x(183), d(32, 5)], 'a1b2c3d4', False),
              ('x-load-update-offset', [0x38c00004, x(151), x(55, 5)], 'a1b2c3d4', False)]
    results = []
    for engine in ['interp', 'legacy', 'canonical']:
        for name, words, expected, unsupported in cases:
            jobs = [('flash', words, expected, unsupported)]
            if name in ['lmw', 'stmw', 'lswi', 'stswi']:
                jobs.append(('split', words, None, True))
            if name == 'd36-32':
                jobs += [('ram', words, 'a1b2c3d4', False),
                         ('warm', words, 'a1b2c3d4', False),
                         ('denied', [d(36), 0x48000000], None, False),
                         ('missing', words, None, True),
                         ('prealias', words, None, True),
                         ('real', words, 'a1b2c3d4', False),
                         ('bat', [mtspr(8, 536), mtspr(9, 537)] + words, 'a1b2c3d4', False),
                         ('bat-lower', [mtspr(9, 537), mtspr(8, 536)] + words, 'a1b2c3d4', False),
                         ('bat-ram', [mtspr(9, 537), mtspr(8, 536)] + words, 'a1b2c3d4', False),
                         ('bat-ro', [mtspr(9, 537), mtspr(8, 536), d(36), 0x48000000], None, False),
                         ('bat-change', [mtspr(9, 537), mtspr(8, 536), d(36), mtspr(10, 537),
                                         d(32, 5), mtspr(11, 536), d(32, 7)], None, False),
                         ('literal-ram', [(31 << 26) | (8 << 21) | (15 << 16) | (210 << 1)] + words, 'a1b2c3d4', False)]
            for mode, program, expected_value, refused in jobs:
                arm = f'{engine}.{name}.{mode}'
                raw = output / f'{arm}.raw'
                env = {k: v for k, v in os.environ.items() if not k.startswith(('NS_', 'SHEEP_'))}
                env.update(NS_TEST_HEX=' '.join(f'{w:08x}' for w in program),
                           NS_TEST_DATA_MMU='gate-off', NS_TEST_DATA_MMU_OUT=str(raw),
                           NS_TEST_NATIVE_GUARD=mode, NS_TEST_DUMP='1',
                           NS_TEST_JIT='0' if engine == 'interp' else '1',
                           NS_USE_JIT='0' if engine == 'interp' else '1',
                           NS_GUEST_DATA_MMU='0', SDL_VIDEODRIVER='dummy',
                           NS_GUEST_INSTRUCTION_MMU='1' if engine == 'canonical' else '0',
                           NS_GUEST_INSTRUCTION_A64='1' if engine == 'canonical' else '0',
                           NS_GUEST_INSTRUCTION_A64_TRACE='1', NS_JIT_DEBUG_PC='10004000')
                reason = ''
                try:
                    process = subprocess.run([str(root / 'src/Unix/SheepShaver'), '--config', str(prefs)],
                                             env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=12)
                    log = process.stdout.decode(errors='replace')
                    (output / f'{arm}.log').write_text(log)
                    if mode == 'prealias':
                        assert process.returncode == 42, 'late activation did not refuse'
                        assert 'FULLY aliased' in log and 'activation-refused prior_alias=1 active=0' in log, 'missing real alias/refusal witness'
                        device = fields(Path(str(raw) + '.native'))
                        assert device['reads'] == device['writes'] == device['active'] == '0', 'late activation/effect'
                        assert device['code_before'] == device['code_after'], 'unrelated code alias effect'
                    elif refused:
                        assert process.returncode != 0, 'refusal did not stop'
                        assert '[CORE99-NATIVE-FIXTURE] IO' not in log, 'effect before refusal'
                        assert ('[CORE99-NATIVE-GUARD] FATAL' in log or
                                ('[GUEST-DATA-MMU] FATAL' in log and mode == 'missing')), 'wrong failure'
                        if mode == 'split':
                            state = fields(Path(str(raw) + '.native'))
                            assert state['refused'] == '1' and state['reads'] == state['writes'] == '0', 'unclosed split refusal'
                            assert state['gpr5'] == '55aa5aa5' and state['first_ram_word'] == state['direct_first_word'] == '87654321', 'partial register/RAM effect'
                    else:
                        assert process.returncode == 0, f'exit {process.returncode}'
                        state, device = fields(raw), fields(Path(str(raw) + '.native'))
                        assert device['code_before'] == device['code_after'], 'IR0 instruction backing changed'
                        if mode == 'warm' and engine != 'interp':
                            assert device['warm_entry'] == '1', 'old-policy cache not live'
                        if mode in ['denied', 'bat-ro']:
                            assert device['reads'] == device['writes'] == '0', 'denied device effect'
                            assert state['gpr3'] == ('10004120' if mode == 'bat-ro' else '10012120'), 'fault changed base register'
                            assert state['dar'] == ('10004120' if mode == 'bat-ro' else '10012120') and state['srr0'] == ('10004008' if mode == 'bat-ro' else '10004000'), 'fault address/PC'
                            assert state['dsisr'] == '0a000000', 'protection store fault'
                            assert state['handler_save'] != 'feedface', 'handler not executed'
                        elif mode == 'bat-ram':
                            assert device['reads'] == device['writes'] == '0', 'BAT RAM chip effect'
                            assert device['bat_ram_word'] == 'a1b2c3d4' and device['bat_direct_word'] == '99887766', 'BAT physical RAM target'
                            assert state['gpr5'] == 'a1b2c3d4', 'BAT RAM read'
                        elif mode == 'bat-change':
                            assert device['reads'] == '0' and device['writes'] == '1', 'changed BAT chip effects'
                            assert state['gpr5'] == '66778899' and device['gpr7'] == '99887766', 'changed/lower/invalidation result'
                            assert device['bat_ram_word'] == '66778899' and device['bat_direct_word'] == '99887766', 'unrelated BAT alias effect'
                        elif mode == 'literal-ram':
                            assert device['reads'] == device['writes'] == '0', 'literal RAM chip effect'
                            assert state['low_word'] == 'a1b2c3d4' and state['direct_word'] == '55667788', 'literal EA did not translate to RAM'
                            assert state['gpr5'] == 'a1b2c3d4', 'literal RAM load'
                        elif mode == 'ram':
                            assert device['reads'] == device['writes'] == '0', 'RAM chip effect'
                            assert state['direct_word'] == 'a1b2c3d4' and state['low_word'] == '11223344', 'legacy RAM semantics'
                        else:
                            assert device['reads'] == device['writes'] == '1', 'not exactly one read and one write'
                            if expected_value:
                                assert state['gpr5'] == expected_value, f'load {state["gpr5"]}'
                            # Observe stored chip bytes independently: a reversed
                            # store/load round trip alone could hide two errors.
                            if 'update-offset' in name:
                                assert state['gpr3'] == '10012124', 'update base'
                                assert device['chip_next_word'] == 'a1b2c3d4', 'update address'
                            else:
                                expected_chip = ('11223344' if name.startswith('fp') else
                                    'd4c3b2a1' if name.startswith('x662-') else
                                    'd4c33344' if name.startswith('x918-') else
                                    'd4223344' if name.startswith(('d38-', 'd39-', 'x215-', 'x247-')) else
                                    'c3d43344' if name.startswith(('d44-', 'd45-', 'x407-', 'x439-')) else 'a1b2c3d4')
                                assert device['chip_word'] == expected_chip, 'stored byte order/value'
                        if engine == 'canonical':
                            assert '[GUEST-IJIT] pc=10004000 status=Complete' in log, 'canonical emitted path absent'
                        elif engine == 'legacy':
                            assert 'compile_one FALLBACK->inline-interp' in log, 'legacy emitted path absent'
                except (AssertionError, KeyError, OSError, subprocess.TimeoutExpired) as exc:
                    reason = str(exc)
                    if isinstance(exc, subprocess.TimeoutExpired):
                        (output / f'{arm}.log').write_bytes(exc.stdout or b'')
                results.append({'arm': arm, 'pass': not reason, 'reason': reason})
                print(f'NATIVE-GUARD {arm} {"FAIL " + reason if reason else "PASS"}', flush=True)
    (output / 'results.json').write_text(json.dumps(results, indent=2) + '\n')
    failed = sum(not r['pass'] for r in results)
    print(f'NATIVE-GUARD total={len(results)} failed={failed} retained={output}')
    return bool(failed)


if __name__ == '__main__':
    raise SystemExit(main())
