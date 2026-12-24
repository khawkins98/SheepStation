#!/usr/bin/env python3
"""Compile actual marker-bounded adapter; no copied selector or exported test API."""
import pathlib
import subprocess
import tempfile
import re
import sys
import signal
from collections import Counter

tests_dir = pathlib.Path(__file__).resolve().parent
here = tests_dir.parent
source = here.parent / 'kpx_cpu/src/cpu/ppc/ppc-execute.cpp'
text = source.read_text()
start, end = '// NS_COPY_ENTRY_AUDIT_TEST_BEGIN', '// NS_COPY_ENTRY_AUDIT_TEST_END'
assert text.count(start) == text.count(end) == 1
adapter = text[text.index(start):text.index(end)]
helper_path = here.parent / 'kpx_cpu/guest_data_mmu_live.cpp'
helper = helper_path.read_text().replace('"../machine/guest_data_mmu_backend.h"',
            '"' + str(here / 'guest_data_mmu_backend.h') + '"')
# Fixture-only observation of the REAL private reader entry and availability.
# No production reader/provider change or copied translation logic.
reader_entry = 'static bool live_read_phys_be32(void *, uint32_t pa, uint32_t *out_value)\n{'
assert helper.count(reader_entry) == 1
helper = helper.replace(reader_entry, reader_entry + '\n\t++ns_test_private_reads;')
assert helper.count('pml_live_try_arch_state(&c.pml)') == 1
helper = helper.replace('pml_live_try_arch_state(&c.pml)', 'ns_test_pml_capture(&c.pml)')
with tempfile.TemporaryDirectory(prefix='ns-copy-entry-test-') as work:
    work = pathlib.Path(work)
    (work / 'native_copy_entry_adapter.inc').write_text(adapter)
    (work / 'helper.cpp').write_text(helper)
    command = ['c++', '-std=c++11', '-g', '-DMACHINE_PROFILE_STANDALONE_TEST',
               '-include', 'cstdint', '-include', 'cstring', '-include', 'cstdlib',
               '-include', 'cstdio', '-include', 'cassert', '-I../include',
               '-I' + str(work), '-I../kpx_cpu',
               '-DNS_TYPED_HELPER_SOURCE="' + str(work / 'helper.cpp') + '"',
               'tests/test_native_copy_entry_typed.cpp', 'guest_data_mmu.cpp',
               'paged_mmu.cpp', 'paged_mmu_live.cpp', 'mmio_bus.cpp', 'machine_profile.cpp', 'namespace_admission.cpp', 'vm_data_realm.cpp',
               '-o', str(work / 'test')]
    subprocess.run(command, cwd=here, check=True, timeout=120)
    subprocess.run([str(work / 'test')], cwd=here, check=True, timeout=30)
    if '--snapshot-walk-mutation' in sys.argv:
        old = 'if(pass && !walk_equal(initial[index],walk)) return Status::Changed;'
        assert helper.count(old) == 1
        (work / 'helper.cpp').write_text(helper.replace(old, '(void)pass;'))
        subprocess.run(command, cwd=here, check=True, capture_output=True, timeout=120)
        result = subprocess.run([str(work / 'test')], cwd=here, capture_output=True, timeout=30)
        if result.returncode != -signal.SIGABRT or b'FAILED ' not in result.stderr:
            raise RuntimeError(f'snapshot-walk: not assertion-killed ({result.returncode})')
        print('NATIVE-COPY-SNAPSHOT WALK-MUTATION KILLED identical-payload-remap=1')
        (work / 'helper.cpp').write_text(helper)
    if '--mutations' in sys.argv:
        mutations = [
            ('attachment', 'adapter', 'newsheep::nkdr::guest_data_mmu_live_observe_copy_entry(request, &summary, stderr);', '(void)summary;'),
            ('latch', 'adapter', 'ns_nk_copy_entry_typed_selected = true;', 'ns_nk_copy_entry_typed_selected = false;'),
            ('intent', 'helper', 'operand == 1,read_word', 'false,read_word'),
            ('second-pass', 'helper', 'pass < 2', 'pass < 1'),
            ('helper-flush', 'helper', 'const int flushed = fflush(file);', 'const int flushed = 0;'),
            ('adapter-flush', 'adapter', 'const int flushed = fflush(stderr);', 'const int flushed = 0;'),
            ('read-budget', 'helper', 'r.summary.attempted_reads >= 1024', 'false'),
            ('before-attachment', 'helper', '!capture_equal(first,before)', 'false'),
            ('after-attachment', 'helper', '!capture_equal(first,after)', 'false'),
            ('walk-attachment', 'helper', 'if (pass && !walk_equal(previous[index],walk)) s.status = Status::Changed;', '(void)pass;'),
        ]
        # Delete EACH comparison in the actual private evidence comparators.
        regions = [('arch', 'static bool arch_state_equal', 'static bool cpu_pml_register_parity'),
                   ('extent', 'static bool extent_equal', 'static bool geometry_equal'),
                   ('geometry', 'static bool geometry_equal', 'static bool capture_equal'),
                   ('capture', 'static bool capture_equal', 'static Status capture_status'),
                   ('custody', 'static Status capture_status', 'struct Record'),
                   ('walk', 'static bool walk_equal', 'static bool emit_walk')]
        for name, begin, end in regions:
            region = helper[helper.index(begin):helper.index(end)]
            for i, match in enumerate(re.finditer(r'\b(?:[abxy]\.[\w.\[\]]+|r\.[\w.]+)\s*(==|!=)\s*(?:[abxy]\.[\w.\[\]]+|c\.cpu\.[\w.]+)', region)):
                old = match.group(0)
                replacement = 'true' if match.group(1) == '==' else 'false'
                mutations.append((name + '-' + str(i), 'helper', region,
                                  region[:match.start()] + replacement + region[match.end():]))
        for old in ['arch_state_equal(a.cpu.state, b.cpu.state)', 'arch_state_equal(a.pml, b.pml)',
                    'geometry_equal(a.geometry, b.geometry)']:
            mutations.append(('nested-' + str(len(mutations)), 'helper', old, 'true'))
        expected = {'attachment':1, 'latch':1, 'intent':1, 'second':1, 'helper':1,
                    'adapter':1, 'read':1, 'before':1, 'after':1, 'walk':20,
                    'arch':5, 'extent':4, 'geometry':4, 'capture':9, 'custody':5, 'nested':3}
        inventory = Counter(name.split('-')[0] for name, *_ in mutations)
        assert inventory == expected and len(mutations) == 59, inventory
        print('MUTATION-INVENTORY', dict(sorted(inventory.items())), flush=True)
        killed = 0
        for name, target, old, new in mutations:
            original = adapter if target == 'adapter' else helper
            if original.count(old) != 1:
                raise RuntimeError(f'{name}: expected unique mutation site, got {original.count(old)}')
            changed = original.replace(old, new)
            (work / 'native_copy_entry_adapter.inc').write_text(changed if target == 'adapter' else adapter)
            (work / 'helper.cpp').write_text(changed if target == 'helper' else helper)
            mutant_command = command
            compiled = subprocess.run(mutant_command, cwd=here, capture_output=True, timeout=120)
            if compiled.returncode:
                raise RuntimeError(f'{name}: BROKEN compile\n{compiled.stderr.decode()}')
            result = subprocess.run([str(work / 'test')], cwd=here, capture_output=True, timeout=30)
            if result.returncode == 0:
                raise RuntimeError(f'{name}: SURVIVED')
            if result.returncode != -signal.SIGABRT or b'FAILED ' not in result.stderr:
                raise RuntimeError(f'{name}: BROKEN runtime exit={result.returncode}, not an assertion kill')
            killed += 1
            print(f'MUTATION {name} KILLED', flush=True)
        print(f'NATIVE-COPY-TYPED MUTATIONS killed={killed} total={len(mutations)} survived=0')
        # Redundant checks are explicitly NOT counted as kills: full equality to
        # the initially validated capture already preserves these invariants.
        for phase in ('before', 'after'):
            old = f'capture_status({phase},q) != Status::ObservedConsistent'
            assert helper.count(old) == 1
            (work / 'helper.cpp').write_text(helper.replace(old, 'false'))
            (work / 'native_copy_entry_adapter.inc').write_text(adapter)
            subprocess.run(command, cwd=here, check=True, capture_output=True, timeout=120)
            result = subprocess.run([str(work / 'test')], cwd=here, capture_output=True, timeout=30)
            if result.returncode != 0 or b'NATIVE-COPY-TYPED PASS' not in result.stdout:
                raise RuntimeError(f'redundant-{phase}: unexpected outcome {result.returncode}')
            print(f'REDUNDANCY {phase}-capture-status SURVIVED-EXPECTED protected-by-initial-validation-and-full-capture-equality', flush=True)
        print('NATIVE-COPY-TYPED REDUNDANCY expected=2 observed=2 (excluded-from-kills)')
