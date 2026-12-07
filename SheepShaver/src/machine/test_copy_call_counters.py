#!/usr/bin/env python3
"""Bounded actual-callback accounting controls; no native/guest acceptance."""
import argparse
import pathlib
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[3]
SOURCE = ROOT / 'SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp'
FIXTURE = pathlib.Path(__file__).with_suffix('.cpp')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--mutations', action='store_true')
    parser.add_argument('--ubsan', action='store_true')
    args = parser.parse_args()
    source = SOURCE.read_text()
    begin = '// NS_COPY_CALL_COUNTER_TEST_BEGIN'
    end = '// NS_COPY_CALL_COUNTER_TEST_END'
    assert source.count(begin) == source.count(end) == 1
    callback = source.split(begin)[1].split(end)[0]
    variants = [('baseline', callback)]
    if args.mutations:
        replacements = [
            ('lost-prefilter-status', '++counts.prefilter_status[Counters::status_index(unsigned(status))];', ''),
            ('lost-full-status', '++(entry?counts.full_status:counts.endpoint_status)[Counters::status_index(unsigned(status))];', ''),
            ('lost-shadow-phase', 'copy_call_counters[ns_m18_vm_shadow_active_flag!=0]', 'copy_call_counters[0]'),
            ('lost-after-cap', '++counts.after_cap;', ''),
            ('lost-prefix-duplicate', 'hits==0?0:hits==1?2:1', 'hits==0?0:hits==1?2:0'),
        ]
        for name, old, new in replacements:
            assert callback.count(old) == 1, name
            variants.append((name, callback.replace(old, new)))
    with tempfile.TemporaryDirectory(prefix='copy-call-counter-') as tmp:
        tmp = pathlib.Path(tmp)
        for name, body in variants:
            (tmp / 'copy_call_counter_adapter.inc').write_text(body)
            binary = tmp / name
            cmd = ['clang++', '-std=c++17', '-O1', '-g', '-I' + str(tmp),
                   '-I' + str(ROOT / 'SheepShaver/src/include'),
                   '-I' + str(ROOT / 'SheepShaver/src/kpx_cpu'),
                   '-I' + str(ROOT / 'SheepShaver/src'),
                   '-I' + str(ROOT / 'SheepShaver/src/Unix'),
                   str(FIXTURE), '-o', str(binary)]
            if args.ubsan:
                cmd[1:1] = ['-fsanitize=undefined', '-fno-sanitize-recover=all']
            subprocess.run(cmd, check=True, timeout=60)
            result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=20)
            if name == 'baseline':
                print(result.stdout, end='')
                if result.returncode:
                    print(result.stderr, end='')
                    raise SystemExit(result.returncode)
            else:
                if result.returncode == 0 or 'FAILED ' not in result.stderr:
                    raise SystemExit('mutation not killed: ' + name)
                print('MUTATION KILLED ' + name)


if __name__ == '__main__':
    main()
