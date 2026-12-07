#!/usr/bin/env python3
"""Actual OF SHEEP entry + strict marshaller + closed live RAM provider.

Synthetic guest context, no ROM, boot or NVRAM persistence. Per-process explicit
prefs and output token bind each observed entry, delivery and untouched tail.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path)
    parser.add_argument('--binary', type=Path, help='Explicit retained experimental binary; default is this checkout build')
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    output = args.output or Path(tempfile.mkdtemp(prefix='ns-ofci-cpu-'))
    output.mkdir(parents=True, exist_ok=True)
    prefs = output / 'prefs'
    prefs.write_text('nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n')
    binary = args.binary or root / 'src/Unix/SheepShaver'
    results = []
    for engine in ['interp', 'legacy', 'canonical']:
      for mode in ['getprop', 'exit', 'exit-warm', 'exit-warm-chain', 'exit-cycle', 'durable', 'queue', 'probe-ram', 'probe-denied', 'probe-literal']:
        arm = f'{engine}.{mode}'
        raw = output / f'{arm}.raw'
        chain = mode in ['exit-warm-chain', 'exit-cycle']
        words = '39080001 48000ffc' if chain else '180019c2'
        if mode in ['durable', 'queue']:
            words = '38800040 98830000 38800044 98830000 88a30000 70a00080 4182fff8 388000ff 98830000 88a30000'
        if mode == 'queue':
            words = '38800040 98830000 38800044 98830000 38a50001'
        if mode.startswith('probe-'):
            words = '90830000 48000000' if mode == 'probe-denied' else '90830000 80a30000'
            if mode == 'probe-literal':
                words = '7d0f01a4 ' + words
        env = {k: v for k, v in os.environ.items() if not k.startswith(('NS_', 'SHEEP_'))}
        env.update(NS_TEST_HEX=words, NS_TEST_DATA_MMU='gate-off',
                   NS_TEST_DATA_MMU_OUT=str(raw), NS_TEST_DUMP='1',
                   NS_TEST_JIT='0' if engine == 'interp' else '1',
                   NS_USE_JIT='0' if engine == 'interp' else '1', NS_GUEST_DATA_MMU='0',
                   SDL_VIDEODRIVER='dummy', NS_GUEST_INSTRUCTION_MMU='1' if engine == 'canonical' else '0',
                   NS_GUEST_INSTRUCTION_A64='1' if engine == 'canonical' else '0',
                   NS_GUEST_INSTRUCTION_A64_TRACE='1', NS_IJIT_REAL_CHAIN_CENSUS='1',
                   NS_JIT_DEBUG_PC='10005000' if chain else '10004000')
        if engine == 'canonical':
            env['NS_IJIT_CACHE'] = '1'
        if mode in ['durable', 'queue']:
            env.update(NS_TEST_NATIVE_GUARD='flash', NS_TEST_NATIVE_OWNER=mode)
        elif mode.startswith('probe-'):
            env.update(NS_TEST_NATIVE_OWNER='probe', NS_TEST_NATIVE_GUARD={'probe-ram': 'ram', 'probe-denied': 'denied', 'probe-literal': 'literal-ram'}[mode])
        else:
            env['NS_TEST_OFCI_CPU'] = mode
        process = subprocess.run([str(binary), '--config', str(prefs)], env=env,
                                 stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=15)
        log = process.stdout.decode(errors='replace')
        (output / f'{arm}.log').write_text(log)
        reason = ''
        try:
            assert process.returncode == 0, f'exit {process.returncode}'
            suffix = '.durable' if mode in ['durable', 'queue'] or mode.startswith('probe-') else '.ofci'
            values = dict(part.split('=', 1) for part in Path(str(raw) + suffix).read_text().split())
            if mode in ['durable', 'queue']:
                for key, expected in {'ok': '1', 'seals': '1', 'submitted': '1', 'durable': '1',
                                      'failed': '0', 'generation': '2', 'reopened': '44', 'queued_before_stop': '1'}.items():
                    assert values[key] == expected, (key, values)
                assert int(values['pumps']) >= 4
            elif mode.startswith('probe-'):
                for key, expected in {'ok': '1', 'seals': '0', 'submitted': '0', 'durable': '0', 'failed': '0', 'generation': '1', 'firmware': '1', 'reads': '0', 'writes': '0'}.items():
                    assert values[key] == expected, (key, values)
            else:
                assert '[OFCI-CPU-FIXTURE] actual_entry phase=before value=00002400' in log
                assert '[OFCI-CPU-FIXTURE] actual_entry phase=after value=00000000' in log
                for key, expected in {'delivered': '1', 'no_tls_refused': '1', 'tail': 'a7a7a7a7', 'drained': '1'}.items():
                    assert values[key] == expected, (key, values)
                if mode == 'getprop':
                    assert values['bytes'] == '12' and values['exit'] == '0'
                else:
                    assert values['exit'] == values['consumed'] == values['effects'] == '1'
                    assert values['poison'] == ('12345679' if mode == 'exit-cycle' else '12345678')
                    assert values['warm'] == ('0' if mode == 'exit' else '1')
                    if chain:
                        assert values['branch'] == '2'
            if engine == 'canonical':
                entry = '10005000' if chain else '10004000'
                assert f'[GUEST-IJIT] pc={entry} status=Complete' in log, 'missing canonical entry compilation witness'
                if mode == 'exit-cycle':
                    import re
                    assert '[IJIT] canonical translation cache armed=1' in log
                    assert re.search(r'\[IJIT-REAL-CHAIN-CENSUS\] hits=[1-9]\d* consecutive=[1-9]\d* ', log), 'missing warm canonical cache witness'
            elif engine == 'legacy':
                entry = '10005000' if chain else '10004000'
                assert f'JIT-DBG {entry}: compile_one FALLBACK->inline-interp' in log, 'missing legacy bridge witness'
                if chain:
                    import re
                    assert re.search(r'\[JIT-CHAIN\] recorded=\d+ .*patched=[1-9]\d* ', log), 'missing patched chain witness'
            else:
                assert 'engine=interp' in raw.read_text(), 'missing interpreter receipt'
        except (AssertionError, OSError, KeyError) as error:
            reason = str(error)
        results.append({'engine': engine, 'mode': mode, 'passed': not reason, 'reason': reason})
        print(f'OFCI-CPU {arm} {"PASS" if not reason else "FAIL " + reason}', flush=True)
    manifest = {'results': results, 'binary_sha256': hashlib.sha256(binary.read_bytes()).hexdigest(),
                'scope': 'synthetic CPU context; actual OF/provider/exit and one native byte program with real worker/Store/reopen; no ROM, historical map or product journey',
                'artifacts': {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in output.iterdir()
                              if p.is_file() and p.name != 'manifest.json'}}
    (output / 'manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')
    raise SystemExit(any(not r['passed'] for r in results))


if __name__ == '__main__':
    main()
